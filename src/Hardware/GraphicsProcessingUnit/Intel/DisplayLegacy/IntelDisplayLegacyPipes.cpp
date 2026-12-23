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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPipes.hpp"

namespace hardware::intel_display_legacy {

const char* mode_set_family_name(ModeSetFamily family) {
  switch (family) {
    case ModeSetFamily::Gmch: return "gmch";
    case ModeSetFamily::Pch: return "pch";
    case ModeSetFamily::Vlv: return "vlv";
    case ModeSetFamily::Hsw: return "hsw";
  }
  return "?";
}

Optional<ModeSetFamily> mode_set_family(const Chip& chip) {
  const Platform p = chip.platform;
  if (is_vlv_or_chv(p)) return ModeSetFamily::Vlv;
  if (is_ddi(p)) return ModeSetFamily::Hsw;
  if (p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge) {
    if (chip.pch == Pch::IbexPeak || chip.pch == Pch::CougarPoint) return ModeSetFamily::Pch;
    return {};
  }
  if (is_gmch(p)) return ModeSetFamily::Gmch;
  return {};
}

IntelDisplayLegacyPipes::IntelDisplayLegacyPipes(const DisplayIo& io, const PipesConfig& config) : io_(io), family_(mode_set_family(io.chip())) {
  const uint32_t pipes = io.map().pipes();
  pipe_count_ = static_cast<uint8_t>(pipes < kMaxPipes ? pipes : kMaxPipes);
  if (!family_.has_value()) [[unlikely]] return;
  switch (family_.value()) {
    case ModeSetFamily::Gmch: {
      GmchModeSetConfig c;
      c.interrupts = config.interrupts;
      c.pineview_latency = config.pineview_latency;
      pipe_count_ = gmch_.emplace(io, c).pipe_count();
      break;
    }
    case ModeSetFamily::Pch: {
      PchModeSetConfig c;
      c.interrupts = config.interrupts;
      c.latencies = config.latencies;
      pch_.emplace(io, c);
      break;
    }
    case ModeSetFamily::Vlv: {
      VlvModeSetConfig c;
      c.interrupts = config.interrupts;
      c.chv_phy = config.chv_phy;
      c.chv_dpll_md = config.chv_dpll_md;
      vlv_.emplace(io, c);
      break;
    }
    case ModeSetFamily::Hsw: {
      HswModeSetConfig c;
      c.interrupts = config.interrupts;
      c.latencies = config.latencies;
      hsw_.emplace(io, c);
      break;
    }
  }
}

IPipeLifecycle* IntelDisplayLegacyPipes::lifecycle() {
  if (gmch_.has_value()) return &gmch_.value();
  if (pch_.has_value()) return &pch_.value();
  if (vlv_.has_value()) return &vlv_.value();
  if (hsw_.has_value()) return &hsw_.value();
  return nullptr;
}

GmchPipeRequest IntelDisplayLegacyPipes::gmch_request(const PipeTarget& t) const {
  GmchPipeRequest r;
  r.pipe = t.pipe;
  r.mode = t.mode;
  r.source_width = t.source_width;
  r.source_height = t.source_height;
  r.bpc = t.bpc;
  r.dither = t.dither;
  r.reference_khz = t.reference_khz;
  r.reference = t.reference;
  r.lvds_dual_link = t.lvds_dual_link;
  r.pixel_multiplier = t.pixel_multiplier;
  r.port_clock_khz = t.port_clock_khz;
  r.cdclk_khz = t.cdclk_khz;
  r.gamma = t.gamma;
  r.fit = t.fit;
  r.has_plane = t.has_plane;
  r.plane = t.plane;
  return r;
}

PchPipeRequest IntelDisplayLegacyPipes::pch_request(const PipeTarget& t) const {
  PchPipeRequest r;
  r.pipe = t.pipe;
  r.mode = t.mode;
  r.source_width = t.source_width;
  r.source_height = t.source_height;
  r.bpc = t.bpc;
  r.dither = t.dither;
  r.limited_range = t.limited_range;
  r.msa_timing_delay = t.msa_timing_delay;
  r.reference_khz = t.reference_khz;
  r.reference = t.reference;
  r.lvds_dual_link = t.lvds_dual_link;
  r.pixel_multiplier = t.pixel_multiplier;
  r.cdclk_khz = t.cdclk_khz;
  r.gamma = t.gamma;
  r.fit = t.fit;
  r.has_plane = t.has_plane;
  r.plane = t.plane;
  if (pch_.has_value()) {
    // Section 12.10: the link clock of this machine, and on Ivy Bridge the FDI lanes the other pipes hold (B and C share lanes).
    const IntelDisplayLegacyPchModeSet& m = pch_.value();
    r.fdi_link_khz = m.fdi_link_khz();
    // The lanes pipes B and C hold now (the plan puts this pipe's own lanes in its slot).
    r.fdi_lanes_b = t.pipe == 1 ? 0 : m.fdi_lanes_in_use(1);
    r.fdi_lanes_c = t.pipe == 2 ? 0 : m.fdi_lanes_in_use(2);
  }
  return r;
}

VlvPipeRequest IntelDisplayLegacyPipes::vlv_request(const PipeTarget& t) const {
  VlvPipeRequest r;
  r.pipe = t.pipe;
  r.mode = t.mode;
  r.source_width = t.source_width;
  r.source_height = t.source_height;
  r.bpc = t.bpc;
  r.dither = t.dither;
  r.limited_range = t.limited_range;
  r.pixel_multiplier = t.pixel_multiplier;
  r.cdclk_khz = t.cdclk_khz;
  r.gamma = t.gamma;
  r.fit = t.fit;
  r.has_plane = t.has_plane;
  r.plane = t.plane;
  return r;
}

HswPipeRequest IntelDisplayLegacyPipes::hsw_request(const PipeTarget& t) const {
  HswPipeRequest r;
  r.pipe = t.pipe;
  r.transcoder = t.transcoder == PipeTarget::kOwnTranscoder ? t.pipe : t.transcoder;
  r.mode = t.mode;
  r.source_width = t.source_width;
  r.source_height = t.source_height;
  r.bpc = t.bpc;
  r.dither = t.dither;
  r.pixel_multiplier = t.pixel_multiplier;
  r.cdclk_khz = t.cdclk_khz;
  r.gamma = t.gamma;
  r.fit = t.fit;
  r.has_plane = t.has_plane;
  r.plane = t.plane;
  return r;
}

PipePlanCheck IntelDisplayLegacyPipes::check(const PipeTarget& target, const IModeSetEncoder& encoder) const {
  PipePlanCheck why = PipePlanCheck::Ok;
  if (!family_.has_value()) [[unlikely]] return PipePlanCheck::WrongPlatform;
  if (target.pipe >= pipe_count_) [[unlikely]] return PipePlanCheck::NoSuchPipe;
  const Chip& chip = io_.chip();
  bool planned = false;
  switch (family_.value()) {
    case ModeSetFamily::Gmch: planned = plan_gmch_pipe(chip, gmch_request(target), encoder, &why).has_value(); break;
    case ModeSetFamily::Pch: planned = plan_pch_pipe(chip, pch_request(target), encoder, &why).has_value(); break;
    case ModeSetFamily::Vlv: planned = plan_vlv_pipe(chip, vlv_request(target), encoder, &why).has_value(); break;
    case ModeSetFamily::Hsw: planned = plan_hsw_pipe(chip, hsw_request(target), encoder, &why).has_value(); break;
  }
  if (!planned && why == PipePlanCheck::Ok) [[unlikely]] why = PipePlanCheck::ModeInvalid;
  return planned ? PipePlanCheck::Ok : why;
}

namespace {

// Runs `call(plan)` for the plan of `make()`; InvalidArgument with the reason when there is none.
template <typename Plan, typename Make, typename Call>
[[nodiscard]] DisplayStatus with_plan(Make&& make, Call&& call, PipePlanCheck* why) {
  PipePlanCheck check = PipePlanCheck::Ok;
  const Optional<Plan> plan = make(&check);
  if (!plan.has_value()) [[unlikely]] {
    if (why) *why = check == PipePlanCheck::Ok ? PipePlanCheck::ModeInvalid : check;
    return DisplayStatus::InvalidArgument;
  }
  if (why) *why = PipePlanCheck::Ok;
  return call(plan.value());
}

}  // namespace

DisplayStatus IntelDisplayLegacyPipes::enable(const PipeTarget& target, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma, PipePlanCheck* why) {
  if (!family_.has_value()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (target.pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  const Chip& chip = io_.chip();
  DisplayStatus status = DisplayStatus::WrongPlatform;
  switch (family_.value()) {
    case ModeSetFamily::Gmch:
      status = with_plan<GmchPipePlan>([&](PipePlanCheck* c) { return plan_gmch_pipe(chip, gmch_request(target), encoder, c); },
                                       [&](const GmchPipePlan& p) { return gmch_->enable_pipe(p, encoder, gamma); }, why);
      break;
    case ModeSetFamily::Pch:
      status = with_plan<PchPipePlan>([&](PipePlanCheck* c) { return plan_pch_pipe(chip, pch_request(target), encoder, c); },
                                      [&](const PchPipePlan& p) { return pch_->enable_pipe(p, encoder, gamma); }, why);
      break;
    case ModeSetFamily::Vlv:
      status = with_plan<VlvPipePlan>([&](PipePlanCheck* c) { return plan_vlv_pipe(chip, vlv_request(target), encoder, c); },
                                      [&](const VlvPipePlan& p) { return vlv_->enable_pipe(p, encoder, gamma); }, why);
      break;
    case ModeSetFamily::Hsw:
      status = with_plan<HswPipePlan>([&](PipePlanCheck* c) { return plan_hsw_pipe(chip, hsw_request(target), encoder, c); },
                                      [&](const HswPipePlan& p) { return hsw_->enable_pipe(p, encoder, gamma); }, why);
      break;
  }
  encoders_[target.pipe] = status == DisplayStatus::Ok ? &encoder : nullptr;
  return status;
}

DisplayStatus IntelDisplayLegacyPipes::take_over(const PipeTarget& target, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                                 TakeoverResult* result, PipePlanCheck* why) {
  if (!family_.has_value()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (target.pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  const Chip& chip = io_.chip();
  DisplayStatus status = DisplayStatus::WrongPlatform;
  switch (family_.value()) {
    case ModeSetFamily::Gmch:
      status = with_plan<GmchPipePlan>([&](PipePlanCheck* c) { return plan_gmch_pipe(chip, gmch_request(target), encoder, c); },
                                       [&](const GmchPipePlan& p) { return gmch_->take_over(p, encoder, clocks, result); }, why);
      break;
    case ModeSetFamily::Pch:
      status = with_plan<PchPipePlan>([&](PipePlanCheck* c) { return plan_pch_pipe(chip, pch_request(target), encoder, c); },
                                      [&](const PchPipePlan& p) { return pch_->take_over(p, encoder, clocks, result); }, why);
      break;
    case ModeSetFamily::Vlv:
      status = with_plan<VlvPipePlan>([&](PipePlanCheck* c) { return plan_vlv_pipe(chip, vlv_request(target), encoder, c); },
                                      [&](const VlvPipePlan& p) { return vlv_->take_over(p, encoder, clocks, result); }, why);
      break;
    case ModeSetFamily::Hsw:
      status = with_plan<HswPipePlan>([&](PipePlanCheck* c) { return plan_hsw_pipe(chip, hsw_request(target), encoder, c); },
                                      [&](const HswPipePlan& p) { return hsw_->take_over(p, encoder, clocks, result); }, why);
      break;
  }
  encoders_[target.pipe] = pipe_in_use(target.pipe) ? &encoder : nullptr;
  return status;
}

DisplayStatus IntelDisplayLegacyPipes::disable(uint8_t pipe) {
  if (!family_.has_value()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  DisplayStatus status = DisplayStatus::WrongPlatform;
  if (gmch_.has_value()) status = gmch_->disable_pipe(pipe);
  else if (pch_.has_value()) status = pch_->disable_pipe(pipe);
  else if (vlv_.has_value()) status = vlv_->disable_pipe(pipe);
  else if (hsw_.has_value()) status = hsw_->disable_pipe(pipe);
  if (!pipe_in_use(pipe)) encoders_[pipe] = nullptr;
  return status;
}

DisplayStatus IntelDisplayLegacyPipes::switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks) {
  if (gmch_.has_value()) return gmch_->switch_off_firmware_pipe(pipe, clocks);
  if (pch_.has_value()) return pch_->switch_off_firmware_pipe(pipe, clocks);
  if (vlv_.has_value()) return vlv_->switch_off_firmware_pipe(pipe, clocks);
  if (hsw_.has_value()) return hsw_->switch_off_firmware_pipe(pipe, clocks);
  return DisplayStatus::WrongPlatform;
}

DisplayStatus IntelDisplayLegacyPipes::update_watermarks() {
  if (gmch_.has_value()) return gmch_->update_watermarks();
  if (pch_.has_value()) return pch_->update_watermarks();
  if (vlv_.has_value()) return vlv_->update_watermarks();
  if (hsw_.has_value()) return hsw_->update_watermarks();
  return DisplayStatus::WrongPlatform;
}

bool IntelDisplayLegacyPipes::pipe_in_use(uint8_t pipe) const {
  if (gmch_.has_value()) return gmch_->pipe_in_use(pipe);
  if (pch_.has_value()) return pch_->pipe_in_use(pipe);
  if (vlv_.has_value()) return vlv_->pipe_in_use(pipe);
  if (hsw_.has_value()) return hsw_->pipe_in_use(pipe);
  return false;
}

IModeSetEncoder* IntelDisplayLegacyPipes::encoder(uint8_t pipe) const {
  if (pipe >= kMaxPipes || !pipe_in_use(pipe)) return nullptr;
  return encoders_[pipe];
}

}  // namespace hardware::intel_display_legacy
