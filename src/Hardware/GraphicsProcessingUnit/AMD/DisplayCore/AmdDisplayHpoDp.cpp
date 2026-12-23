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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoDp.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

constexpr uint64_t kSatPollUs = 100, kSatLimitUs = 100 * 200;     // SAT_UPDATE_PENDING: 100 us x 200 (measured 109 to 868 us)
constexpr uint64_t kRatePollUs = 1, kRateLimitUs = 1 * 10;       // RATE_UPDATE_PENDING: 1 us x 10
constexpr uint64_t kResetPollUs = 1, kResetLimitUs = 1 * 10;     // the encoder and FIFO RESET_DONE waits: 1 us x 10
constexpr uint64_t kBlankPollUs = 10, kBlankLimitUs = 10 * 5000; // VID_STREAM_STATUS: 10 us x 5000
constexpr uint64_t kDpcdPollUs = 5000;                           // the payload table and ACT polls: every 5 ms ...
constexpr uint32_t kDpcdPolls = 30;                              // ... 30 times
constexpr uint32_t kSatUpdateAtAct = 1, kSatUpdateNow = 2;
constexpr uint32_t kGspVsc = 0, kGspSpd = 2, kGspHdr = 3, kGspAdaptiveSync = 5, kGspPps = 11, kPpsSlots = 4;
constexpr uint32_t kPpsPayloadSize = 3;                          // GSP_PAYLOAD_SIZE: 128 bytes over four slots
constexpr uint32_t kPpsLine = 2, kVbid6Line = 3;
constexpr uint32_t kMsaWords = 9, kCustomRegisters = 11;
constexpr uint32_t kVpgCandidates = 16;                          // VPG instances are numbered below this on every table

// The DPCD bits the payload allocation reads (DP 1.2 MST / DP 2.0; the document names them, the reference's drm_dp.h gives the bits).
constexpr uint8_t kPayloadTableUpdated = 0x01, kActHandled = 0x02;
constexpr uint8_t kLaneCrDone = 0x1, kLaneEqDone = 0x2, kLaneSymbolLocked = 0x4, kInterlaneAligned = 0x01;

constexpr uint32_t le24(const uint8_t* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16; }

// NUM_LANES codes: 0, 1, 3 for 1, 2, 4 lanes.
bool lane_code(uint32_t lanes, uint32_t* code) {
  switch (lanes) {
    case 1: *code = 0; return true;
    case 2: *code = 1; return true;
    case 4: *code = 3; return true;
    default: return false;
  }
}

bool depth_code(uint32_t bpc, uint32_t* code) {
  switch (bpc) {
    case 6: *code = 0; return true;
    case 8: *code = 1; return true;
    case 10: *code = 2; return true;
    case 12: *code = 3; return true;
    default: return false;
  }
}

bool pixel_encoding_code(AmdDisplayDpEncoding encoding, uint32_t* code) {
  switch (encoding) {
    case AmdDisplayDpEncoding::Rgb: case AmdDisplayDpEncoding::YCbCr444: case AmdDisplayDpEncoding::RgbWideGamut: *code = 0; return true;
    case AmdDisplayDpEncoding::YCbCr422: *code = 1; return true;
    case AmdDisplayDpEncoding::YCbCr420: *code = 2; return true;
    case AmdDisplayDpEncoding::YOnly: *code = 3; return true;
    default: return false;
  }
}

bool resources_of(const AmdDisplayIdentity& identity, AmdDisplayResources* out) {
  *out = AmdDisplayResources{};
  if (!amd_dcn_at_least_31(amd_dcn_group(identity.version))) return false;
  return amd_display_resources(identity, out);
}

constexpr bool valid_uhbr(uint32_t rate) { return rate == kAmdDisplayUhbr10 || rate == kAmdDisplayUhbr13_5 || rate == kAmdDisplayUhbr20; }

}  // namespace

// --- Bandwidth -----------------------------------------------------------------------------------------------------------------------

uint64_t amd_display_uhbr_bandwidth_kbps(uint32_t rate_10mbps, uint32_t lanes) {
  if (!valid_uhbr(rate_10mbps) || (lanes != 1 && lanes != 2 && lanes != 4)) [[unlikely]] return 0;
  return uint64_t(rate_10mbps) * lanes * 9671;   // rate x 10000 x lanes x 0.9671
}

AmdDisplayStatus amd_display_hpo_slots(uint64_t stream_kbps, uint64_t link_kbps, AmdDisplayHpoSlots* out) {
  // Both below 2^32 kb/s (far above any link, UHBR20 x 4 is under 2^27): the products below stay exact in 64 bits.
  constexpr uint64_t kLimit = uint64_t{1} << 32;
  if (stream_kbps == 0 || link_kbps == 0 || stream_kbps >= kLimit || link_kbps >= kLimit) [[unlikely]] return S::BadArgument;
  const uint64_t numerator = stream_kbps * kAmdDisplayHpoSlotsPerMtp;
  const uint64_t count = (numerator + link_kbps - 1) / link_kbps;
  if (count > kAmdDisplayHpoSlotsPerMtp) [[unlikely]] return S::BadArgument;
  out->numerator = numerator;
  out->denominator = link_kbps;
  out->count = uint32_t(count);
  return S::Ok;
}

AmdDisplayHpoVcRate amd_display_hpo_vc_rate(const AmdDisplayHpoSlots& slots) {
  AmdDisplayHpoVcRate rate;
  if (slots.denominator == 0 || slots.denominator >= (uint64_t{1} << 32)) [[unlikely]] return rate;
  rate.x = uint32_t(slots.numerator / slots.denominator);
  const uint64_t remainder = slots.numerator % slots.denominator;   // < 2^32, so remainder << 25 < 2^57
  uint64_t y = ((remainder << 25) + slots.denominator - 1) / slots.denominator;
  if (y >= (uint64_t{1} << 25)) {   // the fraction rounded up to a whole slot: carry into X (cannot happen for an exact remainder)
    rate.x += 1;
    y = 0;
  }
  rate.y = uint32_t(y);
  return rate;
}

AmdDisplayStatus amd_display_hpo_hblank_width(uint32_t h_blank_pixels, uint32_t pixel_clock_khz, uint64_t stream_kbps, uint32_t* width) {
  // h_blank < 2^32 and stream < 2^32: the product stays below 2^64.
  if (pixel_clock_khz == 0 || stream_kbps >= (uint64_t{1} << 32)) [[unlikely]] return S::BadArgument;
  const uint64_t value = uint64_t(h_blank_pixels) * stream_kbps / (uint64_t(pixel_clock_khz) * 128);
  if (value > 0xFFFF) [[unlikely]] return S::BadArgument;
  *width = uint32_t(value);
  return S::Ok;
}

AmdDisplayRatio amd_display_pbn_per_slot(uint64_t link_kbps) { return AmdDisplayRatio{link_kbps, 8000ull * 54}; }
AmdDisplayRatio amd_display_stream_pbn(uint64_t stream_kbps) { return AmdDisplayRatio{stream_kbps * 64, 54ull * 8 * 1000}; }

// --- OTG output ---------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus amd_display_set_otg_output(AmdDisplayRegisterMap& registers, AmdDisplayVersion version, uint32_t otg, AmdDisplayOtgOutput output) {
  const AmdDcnGroup group = amd_dcn_group(version);
  if (!amd_dcn_at_least_30(group)) [[unlikely]] return output == AmdDisplayOtgOutput::Dio ? S::MissingRegister : S::NotSupported;
  if (output == AmdDisplayOtgOutput::HpoDp && !amd_dcn_at_least_31(group)) [[unlikely]] return S::NotSupported;   // HPO DP from DCN 3.1
  if (output == AmdDisplayOtgOutput::HpoFrl && version == AmdDisplayVersion::Dcn301) [[unlikely]] return S::NotSupported;   // no HPO FRL
  uint32_t value = 0;
  switch (output) {
    case AmdDisplayOtgOutput::Dio: value = 0; break;
    case AmdDisplayOtgOutput::HpoFrl: value = group == AmdDcnGroup::Dcn401 ? 2 : 1; break;
    case AmdDisplayOtgOutput::HpoDp: value = 2; break;
    default: return S::BadArgument;
  }
  if (!registers.has(R::OtgControl, otg)) [[unlikely]] return S::MissingRegister;
  return amd_update_field(registers, Fd::OtgControl_OtgOutMux, otg, value);
}

// --- Stream clocks ------------------------------------------------------------------------------------------------------------------

bool amd_display_phyd32clk_index(const AmdDisplayIdentity& identity, uint32_t phy, uint32_t* index) {
  if (phy > 6) [[unlikely]] return false;
  uint32_t value = phy;
  if (identity.yellow_carp_b0) {   // the B0 PHY mux: C uses PHYD32CLK F, D uses G
    if (phy == 2) value = 5;
    if (phy == 3) value = 6;
  }
  *index = value;
  return true;
}

AmdDisplayStatus amd_display_hpo_enable_stream_clocks(AmdDisplayPixelClock& clock, AmdDisplayRegisterMap& registers,
                                                      const AmdDisplayIdentity& identity, const AmdDisplayHpoStreamClocks& stream) {
  if (!amd_dcn_at_least_31(amd_dcn_group(identity.version))) [[unlikely]] return S::NotSupported;
  uint32_t phyd32 = 0;
  if (!amd_display_phyd32clk_index(identity, stream.phy, &phyd32)) [[unlikely]] return S::BadArgument;
  S status = S::Ok;
  // 1. DTBCLK_P of the OTG on DTBCLK0 (DCN 3.1.4 and later; DCN 3.1.2 has no DTBCLK_P).
  if (registers.has(R::DtbclkPCntl)) {
    if ((status = clock.set_dtbclk_p(stream.otg, true, 0)) != S::Ok) [[unlikely]] return status;
  }
  // 2. The DTBCLK DTO at the pixel rate.
  if ((status = clock.enable_dtbclk_dto(stream.otg, stream.dtbclk)) != S::Ok) [[unlikely]] return status;
  // 3. DPSTREAMCLK.
  if (registers.has_field(Fd::DpstreamclkCntl_DpstreamclkPipe0En)) {
    status = clock.set_dpstreamclk(stream.otg, true, 0);
  } else {
    status = clock.set_dpstreamclk(stream.stream_encoder, true, stream.otg);
  }
  if (status != S::Ok) [[unlikely]] return status;
  // 4. SYMCLK32 of the stream encoder from the PHY.
  return clock.set_symclk32_se(stream.stream_encoder, true, phyd32);
}

AmdDisplayStatus amd_display_hpo_disable_stream_clocks(AmdDisplayPixelClock& clock, AmdDisplayRegisterMap& registers,
                                                       const AmdDisplayIdentity& identity, const AmdDisplayHpoStreamClocks& stream) {
  if (!amd_dcn_at_least_31(amd_dcn_group(identity.version))) [[unlikely]] return S::NotSupported;
  S status = clock.set_symclk32_se(stream.stream_encoder, false, 0);
  if (status != S::Ok) [[unlikely]] return status;
  if (registers.has_field(Fd::DpstreamclkCntl_DpstreamclkPipe0En)) {
    status = clock.set_dpstreamclk(stream.otg, false, 0);
  } else {
    status = clock.set_dpstreamclk(stream.stream_encoder, false, 0);
  }
  if (status != S::Ok) [[unlikely]] return status;
  return clock.disable_dtbclk_dto(stream.otg, stream.dtbclk);
}

// --- Link encoder -------------------------------------------------------------------------------------------------------------------

AmdDisplayHpoDpLinkEncoder::AmdDisplayHpoDpLinkEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity)
    : registers_(registers), time_(time) {
  AmdDisplayResources resources;
  if (resources_of(identity, &resources)) {
    links_ = resources.hpo_dp_link;
    streams_ = resources.hpo_dp_stream;
  }
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::check(uint32_t link) const {
  if (!supported()) [[unlikely]] return S::NotSupported;
  if (link >= links_) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpDphySym32Control, link) || !registers_.has(R::DpLinkEncClockControl, link) || !registers_.has(R::DpDphySym32Status, link))
      [[unlikely]]
    return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::enable(uint32_t link, uint32_t lanes) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t code = 0;
  if (!lane_code(lanes, &code)) [[unlikely]] return S::BadArgument;
  uint32_t running = 0;
  if (!registers_.read_field(Fd::DpDphySym32Status_Status, link, &running)) [[unlikely]] return S::MissingRegister;
  if ((status = amd_update_field(registers_, Fd::DpLinkEncClockControl_DpLinkEncClockEn, link, 1)) != S::Ok) [[unlikely]] return status;
  if (running == 0) {
    if ((status = amd_update_field(registers_, Fd::DpDphySym32Control_DphyReset, link, 1)) != S::Ok) [[unlikely]] return status;
    if ((status = amd_update_field(registers_, Fd::DpDphySym32Control_DphyReset, link, 0)) != S::Ok) [[unlikely]] return status;
  }
  return amd_update(registers_, R::DpDphySym32Control, link,
                    {{Fd::DpDphySym32Control_DphyEnable, 1}, {Fd::DpDphySym32Control_PrecoderEnable, 1}, {Fd::DpDphySym32Control_NumLanes, code}});
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::disable(uint32_t link) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::DpDphySym32Control_DphyEnable, link, 0)) != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpLinkEncClockControl_DpLinkEncClockEn, link, 0);
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::set_mode(uint32_t link, AmdDisplayHpoMode mode) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if (mode != AmdDisplayHpoMode::Tps1 && mode != AmdDisplayHpoMode::Tps2 && mode != AmdDisplayHpoMode::Active) [[unlikely]] return S::BadArgument;
  return amd_update_field(registers_, Fd::DpDphySym32Control_Mode, link, uint32_t(mode));
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::set_test_pattern(uint32_t link, ArrayView<const AmdDisplayHpoLaneTest> lanes) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if (lanes.size() == 0 || lanes.size() > 4) [[unlikely]] return S::BadArgument;
  constexpr Fd kSelect[4] = {Fd::DpDphySym32TpConfig_TpSelect0, Fd::DpDphySym32TpConfig_TpSelect1, Fd::DpDphySym32TpConfig_TpSelect2,
                             Fd::DpDphySym32TpConfig_TpSelect3};
  constexpr Fd kPrbs[4] = {Fd::DpDphySym32TpConfig_TpPrbsSel0, Fd::DpDphySym32TpConfig_TpPrbsSel1, Fd::DpDphySym32TpConfig_TpPrbsSel2,
                           Fd::DpDphySym32TpConfig_TpPrbsSel3};
  AmdFieldValue fields[8];
  uint32_t count = 0;
  for (uint32_t lane = 0; lane < lanes.size(); ++lane) {   // (index: the lane number picks the fields)
    const AmdDisplayHpoLaneTest& test = lanes[lane];
    if (uint32_t(test.pattern) > uint32_t(AmdDisplayHpoLanePattern::SquareWave) || uint32_t(test.prbs) > uint32_t(AmdDisplayHpoPrbs::Prbs31)) [[unlikely]]
      return S::BadArgument;
    fields[count++] = {kSelect[lane], uint32_t(test.pattern)};
    fields[count++] = {kPrbs[lane], test.pattern == AmdDisplayHpoLanePattern::Prbs ? uint32_t(test.prbs) : 0u};
  }
  uint32_t value = 0;
  if (!registers_.compose(R::DpDphySym32TpConfig, fields, count, &value)) [[unlikely]] return S::MissingRegister;
  if (!registers_.write(R::DpDphySym32TpConfig, link, value)) [[unlikely]] return S::MissingRegister;
  return amd_update_field(registers_, Fd::DpDphySym32Control_Mode, link, uint32_t(AmdDisplayHpoMode::TestPattern));
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::set_custom_pattern(uint32_t link, ConstByteView pattern) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if (pattern.size() != kAmdDisplayHpoCustomPatternBytes) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpDphySym32TpCustom0, link)) [[unlikely]] return S::MissingRegister;
  for (uint32_t k = 0; k < kCustomRegisters; ++k) {
    if (!registers_.write_laid_out(R::DpDphySym32TpCustom0, link, k, le24(pattern.data() + 3 * k))) [[unlikely]] return S::MissingRegister;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::set_square_wave(uint32_t link, uint32_t width) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has_field(Fd::DpDphySym32TpSqPulse_TpSqPulseWidth)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::DpDphySym32TpSqPulse_TpSqPulseWidth, width)) [[unlikely]] return S::BadArgument;
  return amd_update_field(registers_, Fd::DpDphySym32TpSqPulse_TpSqPulseWidth, link, width);
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::set_slots(uint32_t link, ArrayView<const AmdDisplayHpoVcSlots> channels, bool apply_at_act) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if (channels.size() > kAmdDisplayHpoMaxVcs) [[unlikely]] return S::BadArgument;
  uint32_t total = 0;
  for (const AmdDisplayHpoVcSlots& channel : channels) {
    if (channel.stream_encoder >= streams_ || !amd_fits(registers_, Fd::DpDphySym32SatVc0_SatSlotCount, channel.slots)) [[unlikely]]
      return S::BadArgument;
    total += channel.slots;
  }
  if (total > kAmdDisplayHpoSlotsPerMtp) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpDphySym32SatVc0, link) || !registers_.has(R::DpDphySym32SatUpdate, link)) [[unlikely]] return S::MissingRegister;
  for (uint32_t k = 0; k < kAmdDisplayHpoMaxVcs; ++k) {   // (index: VC k is the register k dwords after SAT_VC0)
    uint32_t value = 0;
    if (k < channels.size()) {
      const AmdFieldValue fields[] = {{Fd::DpDphySym32SatVc0_SatStreamSource, channels[k].stream_encoder},
                                      {Fd::DpDphySym32SatVc0_SatSlotCount, channels[k].slots}};
      if (!registers_.compose(R::DpDphySym32SatVc0, fields, 2, &value)) [[unlikely]] return S::MissingRegister;
    }
    if (!registers_.write_laid_out(R::DpDphySym32SatVc0, link, k, value)) [[unlikely]] return S::MissingRegister;
  }
  status = amd_update_field(registers_, Fd::DpDphySym32SatUpdate_SatUpdate, link, apply_at_act ? kSatUpdateAtAct : kSatUpdateNow);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_poll(registers_, Fd::DpDphySym32Status_SatUpdatePending, link, 0, time_, kSatLimitUs, kSatPollUs);
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::set_vc_rate(uint32_t link, uint32_t stream_encoder, const AmdDisplayHpoVcRate& rate) {
  S status = check(link);
  if (status != S::Ok) [[unlikely]] return status;
  if (stream_encoder >= streams_ || stream_encoder >= kAmdDisplayHpoMaxVcs) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpDphySym32VcRateCntl0, link)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::DpDphySym32VcRateCntl0_StreamVcRateX, rate.x) || !amd_fits(registers_, Fd::DpDphySym32VcRateCntl0_StreamVcRateY, rate.y))
      [[unlikely]]
    return S::BadArgument;
  const AmdFieldValue fields[] = {{Fd::DpDphySym32VcRateCntl0_StreamVcRateX, rate.x}, {Fd::DpDphySym32VcRateCntl0_StreamVcRateY, rate.y}};
  uint32_t value = 0;
  if (!registers_.compose(R::DpDphySym32VcRateCntl0, fields, 2, &value)) [[unlikely]] return S::MissingRegister;
  if (!registers_.write_laid_out(R::DpDphySym32VcRateCntl0, link, stream_encoder, value)) [[unlikely]] return S::MissingRegister;
  return amd_poll(registers_, Fd::DpDphySym32Status_RateUpdatePending, link, 0, time_, kRateLimitUs, kRatePollUs);
}

AmdDisplayStatus AmdDisplayHpoDpLinkEncoder::dp_alt_mode(uint32_t phy, bool* alt_mode) {
  if (!supported()) [[unlikely]] return S::NotSupported;
  uint32_t disabled = 0;
  if (!registers_.has(R::RdpcsPhyCntl6, phy) || !registers_.read_field(Fd::RdpcsPhyCntl6_RdpcsPhyDpaltDisable, phy, &disabled)) [[unlikely]]
    return S::MissingRegister;
  *alt_mode = disabled == 0;
  return S::Ok;
}

// --- MSA ----------------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus amd_display_hpo_misc(const AmdDisplayDpStreamAttributes& attributes, uint8_t* misc0, uint8_t* misc1) {
  const S status = amd_display_dp_misc(attributes, misc0, misc1);
  if (status != S::Ok) [[unlikely]] return status;
  if (attributes.encoding == AmdDisplayDpEncoding::YOnly) *misc1 = uint8_t(*misc1 | 0x80);   // bit 7: Y-only
  return S::Ok;
}

AmdDisplayStatus amd_display_hpo_msa(const AmdDisplayTiming& t, uint64_t pixel_clock_hz, uint8_t misc0, uint8_t misc1, AmdDisplayHpoMsa* out) {
  if (t.interlaced) [[unlikely]] return S::BadArgument;   // interlaced timings are not supported on the 128b/132b path
  const uint64_t h_used = uint64_t(t.h_active) + t.h_border_left + t.h_border_right + t.h_front_porch + t.h_sync_width;
  const uint64_t v_used = uint64_t(t.v_active) + t.v_border_top + t.v_border_bottom + t.v_front_porch + t.v_sync_width;
  if (t.h_total == 0 || t.v_total == 0 || h_used > t.h_total || v_used > t.v_total) [[unlikely]] return S::BadArgument;
  const uint32_t h_width = t.h_active + t.h_border_left + t.h_border_right;
  const uint32_t v_height = t.v_active + t.v_border_top + t.v_border_bottom;
  const uint32_t h_start = t.h_total - h_width - t.h_front_porch;        // hsync width + back porch
  const uint32_t v_start = t.v_total - v_height - t.v_front_porch;       // v_total - borders - v_active - v_front
  constexpr uint32_t k16 = 0xFFFF, k15 = 0x7FFF;
  if ((t.h_total > k16) | (t.v_total > k16) | (h_width > k16) | (v_height > k16) | (t.h_sync_width > k15) | (t.v_sync_width > k15) |
      (pixel_clock_hz == 0) | (pixel_clock_hz >> 48 != 0)) [[unlikely]]
    return S::BadArgument;
  auto lanes = [](uint32_t l0, uint32_t l1, uint32_t l2, uint32_t l3) { return (l0 & 0xFF) | (l1 & 0xFF) << 8 | (l2 & 0xFF) << 16 | (l3 & 0xFF) << 24; };
  auto vfreq = [&](uint32_t shift) { return uint32_t(pixel_clock_hz >> shift) & 0xFF; };
  const uint32_t hsp = t.h_sync_negative ? 0x80 : 0, vsp = t.v_sync_negative ? 0x80 : 0;
  out->words[0] = lanes(0, 0, 0, vfreq(40));
  out->words[1] = lanes(0, 0, 0, vfreq(32));
  out->words[2] = lanes(0, 0, 0, vfreq(24));
  out->words[3] = lanes(t.h_total >> 8, h_start >> 8, h_width >> 8, vfreq(16));
  out->words[4] = lanes(t.h_total, h_start, h_width, vfreq(8));
  out->words[5] = lanes(t.v_total >> 8, v_start >> 8, v_height >> 8, vfreq(0));
  out->words[6] = lanes(t.v_total, v_start, v_height, misc0);
  out->words[7] = lanes(hsp | (t.h_sync_width >> 8), vsp | (t.v_sync_width >> 8), 0, misc1);
  out->words[8] = lanes(t.h_sync_width, t.v_sync_width, 0, 0);
  return S::Ok;
}

// --- Stream encoder -----------------------------------------------------------------------------------------------------------------

AmdDisplayHpoDpStreamEncoder::AmdDisplayHpoDpStreamEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity)
    : registers_(registers), time_(time) {
  AmdDisplayResources resources;
  if (resources_of(identity, &resources)) {
    streams_ = resources.hpo_dp_stream;
    links_ = resources.hpo_dp_link;
  }
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::check(uint32_t se) const {
  if (!supported()) [[unlikely]] return S::NotSupported;
  if (se >= streams_) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpSym32EncControl, se) || !registers_.has(R::DpStreamEncClockControl, se)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::vpg_instance(uint32_t se, uint32_t* vpg) const {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  // The encoder's block runs from its first register to the next encoder's (the DP_STREAM_ENC stride).
  uint64_t first = 0, zero = 0, one = 0;
  if (!registers_.offset(R::DpStreamEncClockControl, se, &first) || !registers_.offset(R::DpStreamEncClockControl, 0, &zero) ||
      !registers_.offset(R::DpStreamEncClockControl, 1, &one) || one <= zero) [[unlikely]]
    return S::MissingRegister;
  const uint64_t end = first + (one - zero);
  for (uint32_t candidate = 0; candidate < kVpgCandidates; ++candidate) {
    uint64_t at = 0;
    if (registers_.offset(R::VpgGenericPacketAccessCtrl, candidate, &at) && at >= first && at < end) {
      *vpg = candidate;
      return S::Ok;
    }
  }
  return S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::enable(uint32_t se, uint32_t link) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (link >= links_) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpStreamMapperControl, se)) [[unlikely]] return S::MissingRegister;
  if ((status = amd_update_field(registers_, Fd::DpStreamEncClockControl_DpStreamEncClockEn, se, 1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::DpSym32EncControl_DpSym32EncReset, se, 1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_poll(registers_, Fd::DpSym32EncControl_DpSym32EncResetDone, se, 1, time_, kResetLimitUs, kResetPollUs)) != S::Ok) [[unlikely]]
    return status;
  if ((status = amd_update_field(registers_, Fd::DpSym32EncControl_DpSym32EncReset, se, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_poll(registers_, Fd::DpSym32EncControl_DpSym32EncResetDone, se, 0, time_, kResetLimitUs, kResetPollUs)) != S::Ok) [[unlikely]]
    return status;
  if ((status = amd_update_field(registers_, Fd::DpSym32EncControl_DpSym32EncEnable, se, 1)) != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpStreamMapperControl_DpStreamLinkTarget, se, link);
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::disable(uint32_t se) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::DpSym32EncControl_DpSym32EncEnable, se, 0)) != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpStreamEncClockControl_DpStreamEncClockEn, se, 0);
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::fifo_reset(uint32_t se, AmdDisplayField reset, AmdDisplayField done) {
  S status = amd_update_field(registers_, reset, se, 1);
  if (status == S::Ok) status = amd_poll(registers_, done, se, 1, time_, kResetLimitUs, kResetPollUs);
  if (status == S::Ok) status = amd_update_field(registers_, reset, se, 0);
  if (status == S::Ok) status = amd_poll(registers_, done, se, 0, time_, kResetLimitUs, kResetPollUs);
  return status;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::unblank(uint32_t se, uint32_t otg, bool crc) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_fits(registers_, Fd::DpStreamEncInputMuxControl_DpStreamEncInputMuxPixelStreamSourceSel, otg)) [[unlikely]] return S::BadArgument;
  status = amd_update_field(registers_, Fd::DpStreamEncInputMuxControl_DpStreamEncInputMuxPixelStreamSourceSel, se, otg);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSym32EncVidStreamControl_VidStreamEnable, se, 1);
  if (status == S::Ok)
    status = fifo_reset(se, Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoReset, Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoResetDone);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoEnable, se, 1);
  if (status == S::Ok) status = fifo_reset(se, Fd::DpStreamEncRampFifo_FifoReset, Fd::DpStreamEncRampFifo_FifoResetDone);
  if (status == S::Ok && crc)
    status = amd_update(registers_, R::DpSym32EncVidCrcControl, se, {{Fd::DpSym32EncVidCrcControl_CrcEnable, 1}, {Fd::DpSym32EncVidCrcControl_CrcContModeEnable, 1}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpStreamEncRampFifo_FifoEnable, se, 1);
  return status;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::blank(uint32_t se) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::DpSym32EncVidStreamControl_VidStreamEnable, se, 0)) != S::Ok) [[unlikely]] return status;
  const S wait = amd_poll(registers_, Fd::DpSym32EncVidStreamControl_VidStreamStatus, se, 0, time_, kBlankLimitUs, kBlankPollUs);
  if (wait == S::MissingRegister) [[unlikely]] return wait;
  status = amd_update_field(registers_, Fd::DpSym32EncSdpControl_SdpStreamEnable, se, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoEnable, se, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpStreamEncRampFifo_FifoEnable, se, 0);
  return status != S::Ok ? status : wait;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::set_pixel_format(uint32_t se, const AmdDisplayHpoPixelFormat& format, bool running) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t encoding = 0, depth = 0;
  if (!pixel_encoding_code(format.encoding, &encoding) || !depth_code(format.bpc, &depth)) [[unlikely]] return S::BadArgument;
  if (running) {
    status = amd_update_field(registers_, Fd::DpSym32EncVidPixelFormatDoubleBufferControl_PixelFormatDoubleBufferEnable, se, 1);
    if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSym32EncVidMsaDoubleBufferControl_MsaDoubleBufferEnable, se, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update(registers_, R::DpSym32EncVidPixelFormat, se,
                    {{Fd::DpSym32EncVidPixelFormat_PixelEncodingType, format.dsc ? 1u : 0u},
                     {Fd::DpSym32EncVidPixelFormat_UncompressedPixelEncoding, encoding},
                     {Fd::DpSym32EncVidPixelFormat_UncompressedComponentDepth, depth}});
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::set_msa(uint32_t se, const AmdDisplayHpoMsa& msa) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has(R::DpSym32EncVidPixelFormat, se)) [[unlikely]] return S::MissingRegister;
  for (uint32_t k = 0; k < kMsaWords; ++k) {   // MSA k is the register 1 + k dwords after VID_PIXEL_FORMAT
    if (!registers_.write_laid_out(R::DpSym32EncVidPixelFormat, se, 1 + k, msa.words[k])) [[unlikely]] return S::MissingRegister;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::set_hblank_width(uint32_t se, uint32_t width) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_fits(registers_, Fd::DpSym32EncHblankControl_HblankMinimumSymbolWidth, width)) [[unlikely]] return S::BadArgument;
  return amd_update_field(registers_, Fd::DpSym32EncHblankControl_HblankMinimumSymbolWidth, se, width);
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::gsp_update(uint32_t se, uint32_t slot, const AmdFieldValue* fields, uint32_t count) {
  uint32_t value = 0;
  if (!registers_.read_laid_out(R::DpSym32EncSdpGspControl0, se, slot, &value)) [[unlikely]] return S::MissingRegister;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t index = uint32_t(fields[i].field);
    if (index >= kAmdDisplayFieldCount || kAmdDisplayFieldRegister[index] != R::DpSym32EncSdpGspControl0) [[unlikely]] return S::MissingRegister;
    const driver::RegisterField place = registers_.field(fields[i].field);
    if (place.bits == 0) [[unlikely]] return S::MissingRegister;
    value = (value & ~place.mask()) | place.place(fields[i].value);
  }
  return registers_.write_laid_out(R::DpSym32EncSdpGspControl0, se, slot, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::set_packets(uint32_t se, const AmdDisplayHpoPackets& packets, bool immediate) {
  uint32_t vpg = 0;
  S status = vpg_instance(se, &vpg);
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_fits(registers_, Fd::DpSym32EncSdpGspControl0_GspTransmissionLineNumber, packets.adaptive_sync_line)) [[unlikely]] return S::BadArgument;
  struct Entry {
    uint32_t slot;
    const AmdDisplayInfoPacket* packet;
  };
  const Entry entries[] = {{kGspVsc, &packets.packets.vsc}, {kGspSpd, &packets.packets.spd}, {kGspHdr, &packets.packets.hdr_static},
                           {kGspAdaptiveSync, &packets.packets.adaptive_sync}};
  bool any = false;
  for (const Entry& e : entries) {
    if (e.slot == kGspHdr && packets.packets.firmware_owns_hdr) continue;
    const uint32_t on = e.packet->valid ? 1 : 0;
    if (e.packet->valid) {
      if ((status = amd_display_vpg_write_packet(registers_, time_, vpg, e.slot, *e.packet, immediate)) != S::Ok) [[unlikely]] return status;
      any = true;
    }
    if (e.slot == kGspAdaptiveSync && e.packet->valid) {
      const AmdFieldValue fields[] = {{Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable, 1},
                                      {Fd::DpSym32EncSdpGspControl0_GspSofReference, 1},
                                      {Fd::DpSym32EncSdpGspControl0_GspTransmissionLineNumber, packets.adaptive_sync_line}};
      status = gsp_update(se, e.slot, fields, 3);
    } else {
      const AmdFieldValue fields[] = {{Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable, on}};
      status = gsp_update(se, e.slot, fields, 1);
    }
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (!any) return S::Ok;
  return amd_update_field(registers_, Fd::DpSym32EncSdpControl_SdpStreamEnable, se, 1);
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::stop_info_packets(uint32_t se) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  const AmdFieldValue off[] = {{Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable, 0}};
  constexpr uint32_t kInfoSlots[] = {kGspVsc, kGspSpd, kGspHdr};
  for (uint32_t slot : kInfoSlots) {
    if ((status = gsp_update(se, slot, off, 1)) != S::Ok) [[unlikely]] return status;
  }
  uint32_t audio = 0;
  if (!registers_.read(R::DpSym32EncSdpAudioControl0, se, &audio)) [[unlikely]] return S::MissingRegister;
  const Fd kAudioTypes[] = {Fd::DpSym32EncSdpAudioControl0_AspEnable, Fd::DpSym32EncSdpAudioControl0_AtpEnable,
                            Fd::DpSym32EncSdpAudioControl0_AipEnable, Fd::DpSym32EncSdpAudioControl0_AcmEnable};
  bool audio_on = false;
  for (Fd f : kAudioTypes) audio_on |= registers_.field(f).take(audio) != 0;
  if (audio_on) return S::Ok;   // the audio packets still need the SDP stream
  return amd_update_field(registers_, Fd::DpSym32EncSdpControl_SdpStreamEnable, se, 0);
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::set_pps(uint32_t se, ConstByteView pps, bool immediate) {
  uint32_t vpg = 0;
  S status = vpg_instance(se, &vpg);
  if (status != S::Ok) [[unlikely]] return status;
  if (pps.size() == 0) {
    const AmdFieldValue off[] = {{Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable, 0}, {Fd::DpSym32EncSdpGspControl0_GspPayloadSize, 0}};
    return gsp_update(se, kGspPps, off, 2);
  }
  if (pps.size() != kPpsBytes) [[unlikely]] return S::BadArgument;
  const AmdFieldValue size[] = {{Fd::DpSym32EncSdpGspControl0_GspPayloadSize, kPpsPayloadSize}};
  if ((status = gsp_update(se, kGspPps, size, 1)) != S::Ok) [[unlikely]] return status;
  AmdDisplayInfoPacket packet;
  packet.valid = true;
  packet.header[0] = 0;
  packet.header[1] = 0x10;   // the PPS SDP type
  packet.header[2] = 127;
  packet.header[3] = 0;
  for (uint32_t part = 0; part < kPpsSlots; ++part) {
    if (!ByteView(packet.payload, 32).copy_from(pps.subview(part * 32, 32))) [[unlikely]] return S::BadArgument;
    if ((status = amd_display_vpg_write_packet(registers_, time_, vpg, kGspPps + part, packet, immediate)) != S::Ok) [[unlikely]] return status;
  }
  const AmdFieldValue line[] = {{Fd::DpSym32EncSdpGspControl0_GspTransmissionLineNumber, kPpsLine}};
  if ((status = gsp_update(se, kGspPps, line, 1)) != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::DpSym32EncVidVbidControl, se,
                      {{Fd::DpSym32EncVidVbidControl_Vbid6CompressedstreamFlagSofReference, 0},
                       {Fd::DpSym32EncVidVbidControl_Vbid6CompressedstreamFlagLineNumber, kVbid6Line}});
  if (status != S::Ok) [[unlikely]] return status;
  const AmdFieldValue on[] = {{Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable, 1}};
  if ((status = gsp_update(se, kGspPps, on, 1)) != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpSym32EncSdpControl_SdpStreamEnable, se, 1);
}

AmdDisplayStatus AmdDisplayHpoDpStreamEncoder::set_audio(uint32_t se, uint32_t azalia, bool enable) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t on = enable ? 1 : 0;
  if (enable) {
    if (!amd_fits(registers_, Fd::DpStreamEncAudioControl_DpStreamEncInputMuxAudioStreamSourceSel, azalia)) [[unlikely]] return S::BadArgument;
    status = amd_update_field(registers_, Fd::DpStreamEncAudioControl_DpStreamEncInputMuxAudioStreamSourceSel, se, azalia);
    if (status == S::Ok && registers_.has_field(Fd::DpStreamEncAudioControl_DpStreamEncApgClockEn))   // absent on DCN 3.1.2
      status = amd_update_field(registers_, Fd::DpStreamEncAudioControl_DpStreamEncApgClockEn, se, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = amd_update(registers_, R::DpSym32EncSdpAudioControl0, se,
                      {{Fd::DpSym32EncSdpAudioControl0_AspEnable, on}, {Fd::DpSym32EncSdpAudioControl0_AtpEnable, on},
                       {Fd::DpSym32EncSdpAudioControl0_AipEnable, on}});
  if (status != S::Ok || !enable) return status;
  return amd_update_field(registers_, Fd::DpSym32EncSdpControl_SdpStreamEnable, se, 1);
}

// --- SST payload ----------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus amd_display_hpo_allocate_sst_payload(AmdDisplayHpoDpLinkEncoder& link, IDpcdAux& aux, driver::ITimeSource& time,
                                                      const AmdDisplayHpoPayload& payload) {
  if (payload.slots.count == 0 || payload.slots.count > kAmdDisplayHpoSlotsPerMtp ||
      (payload.lanes != 1 && payload.lanes != 2 && payload.lanes != 4)) [[unlikely]]
    return S::BadArgument;
  if (!link.supported()) [[unlikely]] return S::NotSupported;
  // 1. The sink's payload table.
  const uint8_t clear = kPayloadTableUpdated;
  if (!aux.dpcd_write(kAmdDisplayDpcdPayloadTableUpdateStatus, ConstByteView(&clear, 1))) [[unlikely]] return S::Failed;
  const uint8_t table[3] = {1, 0, uint8_t(payload.slots.count)};   // VC id 1, start slot 0, slot count
  if (!aux.dpcd_write(kAmdDisplayDpcdPayloadAllocateSet, ConstByteView(table, 3))) [[unlikely]] return S::Failed;
  bool updated = false;
  for (uint32_t poll = 0; poll < kDpcdPolls && !updated; ++poll) {
    uint8_t status = 0;
    if (!aux.dpcd_read(kAmdDisplayDpcdPayloadTableUpdateStatus, ByteView(&status, 1))) [[unlikely]] return S::Failed;
    updated = (status & kPayloadTableUpdated) != 0;
    if (!updated) time.delay_us(kDpcdPollUs);
  }
  if (!updated) [[unlikely]] return S::Timeout;
  // 2. The source's time-slot table, applied with the next ACT.
  const AmdDisplayHpoVcSlots channel{uint8_t(payload.stream_encoder), uint8_t(payload.slots.count)};
  S status = link.set_slots(payload.link, ArrayView<const AmdDisplayHpoVcSlots>(&channel, 1), true);
  if (status != S::Ok) [[unlikely]] return status;
  // 3. ACT, watching for a lost link.
  bool handled = false;
  for (uint32_t poll = 0; poll < kDpcdPolls && !handled; ++poll) {
    uint8_t lane_status[3] = {};
    if (!aux.dpcd_read(Dpcd::kLaneStatus, ByteView(lane_status, 3))) [[unlikely]] return S::Failed;
    bool locked = (lane_status[2] & kInterlaneAligned) != 0;
    constexpr uint8_t kAll = kLaneCrDone | kLaneEqDone | kLaneSymbolLocked;
    for (uint32_t lane = 0; lane < payload.lanes; ++lane) locked &= ((lane_status[lane / 2] >> (4 * (lane % 2))) & kAll) == kAll;
    if (!locked) [[unlikely]] return S::Failed;
    uint8_t update = 0;
    if (!aux.dpcd_read(kAmdDisplayDpcdPayloadTableUpdateStatus, ByteView(&update, 1))) [[unlikely]] return S::Failed;
    handled = (update & kActHandled) != 0;
    if (!handled) time.delay_us(kDpcdPollUs);
  }
  if (!handled) [[unlikely]] return S::Timeout;
  // 4. The VC rate.
  return link.set_vc_rate(payload.link, payload.stream_encoder, amd_display_hpo_vc_rate(payload.slots));
}

}  // namespace hardware::amd_display
