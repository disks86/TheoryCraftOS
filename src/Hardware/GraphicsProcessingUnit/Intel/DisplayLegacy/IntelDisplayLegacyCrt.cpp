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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kVgaSenseBit = 0x10;
constexpr uint32_t kMaxLoadSamples = 1u << 16;   // Gen2: samples of one scan line before the line is declared stuck
constexpr uint64_t kScanlinePollUs = 10;

[[nodiscard]] bool has_vga(const Chip& chip) { return (capabilities(chip).outputs & kOutputVga) != 0; }
[[nodiscard]] bool lynx_point(const Chip& chip) { return chip.pch == Pch::LynxPointH || chip.pch == Pch::LynxPointLp; }

[[nodiscard]] uint32_t scanline(const DisplayIo& io, uint8_t pipe) { return reg::kPipedslLineMask.take(io.read(reg::kPipedsl, pipe)); }

// Polls PIPEDSL every 10 us until `done(line)`; false after 100 ms.
template <typename Done>
[[nodiscard]] bool wait_scanline(const DisplayIo& io, uint8_t pipe, Done done) {
  const uint64_t deadline = io.time().now_us() + kCrtScanlineTimeoutUs;
  while (!done(scanline(io, pipe))) {
    if (io.time().now_us() >= deadline) [[unlikely]] return false;
    io.delay_us(kScanlinePollUs);
  }
  return true;
}

}  // namespace

Optional<reg::Reg> crt_register(const Chip& chip) {
  if (!has_vga(chip)) [[unlikely]] return {};
  if (is_vlv_or_chv(chip.platform)) return reg::kVlvAdpa;
  if (is_pch_split(chip.platform)) return reg::kPchAdpa;
  return reg::kAdpa;
}

bool crt_adpa_hotplug(const Chip& chip) { return is_pch_split(chip.platform) || is_vlv_or_chv(chip.platform); }

uint32_t crt_max_clock_khz(const Chip& chip) {
  if (lynx_point(chip)) return 180000;
  if (chip.platform == Platform::Valleyview) return 270000;
  if (is_gen3(chip.platform) || is_gen4(chip.platform)) return 400000;
  return 350000;
}

CrtModeCheck crt_mode_valid(const Chip& chip, uint32_t clock_khz, uint16_t hdisplay, uint32_t bpc) {
  if (!has_vga(chip)) [[unlikely]] return CrtModeCheck::NoVga;
  if (clock_khz < 25000) [[unlikely]] return CrtModeCheck::ClockTooLow;
  if (clock_khz > crt_max_clock_khz(chip)) [[unlikely]] return CrtModeCheck::ClockTooHigh;
  if (lynx_point(chip)) {
    if (hdisplay > 4096) [[unlikely]] return CrtModeCheck::TooWide;
    if (bpc != 8) [[unlikely]] return CrtModeCheck::WrongBpc;
    const Optional<uint32_t> lanes = fdi_lanes(clock_khz, 24, 270000);
    if (!lanes || *lanes > 2) [[unlikely]] return CrtModeCheck::TooManyLanes;
  }
  return CrtModeCheck::Ok;
}

Optional<uint32_t> crt_value(const Chip& chip, const CrtSettings& settings, CrtDpms dpms) {
  if (!has_vga(chip)) [[unlikely]] return {};
  uint32_t value = crt_adpa_hotplug(chip) ? kAdpaHotplugConfig : 0u;
  value |= (settings.hsync_high ? reg::kAdpaHsyncActiveHigh : 0u) | (settings.vsync_high ? reg::kAdpaVsyncActiveHigh : 0u);
  if (lynx_point(chip)) {
    if (settings.pipe != 0) [[unlikely]] return {};
  } else if (chip.pch == Pch::CougarPoint) {
    if (settings.pipe > 2) [[unlikely]] return {};
    value |= reg::kAdpaPipeSelMaskCpt.place(settings.pipe);
  } else {
    if (settings.pipe > 1) [[unlikely]] return {};
    value |= settings.pipe != 0 ? reg::kAdpaPipeSelMask : 0u;
  }
  switch (dpms) {
    case CrtDpms::On: value |= reg::kAdpaDacEnable; break;
    case CrtDpms::Standby: value |= reg::kAdpaDacEnable | reg::kAdpaHsyncCntlDisable; break;
    case CrtDpms::Suspend: value |= reg::kAdpaDacEnable | reg::kAdpaVsyncCntlDisable; break;
    case CrtDpms::Off: value |= reg::kAdpaHsyncCntlDisable | reg::kAdpaVsyncCntlDisable; break;
  }
  return value;
}

DisplayStatus crt_set_dpms(const DisplayIo& io, const CrtSettings& settings, CrtDpms dpms) {
  const Optional<reg::Reg> adpa = crt_register(io.chip());
  if (!adpa) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<uint32_t> value = crt_value(io.chip(), settings, dpms);
  if (!value || settings.pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (is_gmch(io.platform())) io.write(reg::kBclrpat, 0, settings.pipe);
  io.write(*adpa, *value);
  io.post(*adpa);
  return DisplayStatus::Ok;
}

// --- Detection

DisplayStatus IntelDisplayLegacyCrtDetect::reset() {
  const Optional<reg::Reg> adpa = crt_register(io_.chip());
  if (!adpa) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!crt_adpa_hotplug(io_.chip())) return DisplayStatus::Ok;
  io_.write(*adpa, (io_.read(*adpa) & ~kAdpaHotplugMask) | kAdpaHotplugConfig);
  io_.post(*adpa);
  force_required_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyCrtDetect::detect_hotplug(bool* connected) {
  if (!has_vga(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (connected == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (crt_adpa_hotplug(io_.chip())) return detect_adpa(connected);
  if (!capabilities(io_.chip()).gmch_hotplug) [[unlikely]] return DisplayStatus::WrongPlatform;
  return detect_gmch(connected);
}

DisplayStatus IntelDisplayLegacyCrtDetect::detect_adpa(bool* connected) {
  const reg::Reg adpa = *crt_register(io_.chip());
  const bool pch = is_pch_split(io_.platform());
  DisplayStatus status = DisplayStatus::Ok;
  if (!pch || force_required_) {
    force_required_ = false;
    const uint32_t saved = io_.read(adpa);
    uint32_t trigger = saved | reg::kAdpaCrtHotplugForceTrigger;
    if (pch) trigger &= ~reg::kAdpaDacEnable;
    io_.write(adpa, trigger);
    if (!io_.wait(adpa, reg::kAdpaCrtHotplugForceTrigger, 0, kCrtDetectTimeoutUs, 1000)) [[unlikely]] status = DisplayStatus::Timeout;
    io_.write(adpa, saved);
    io_.post(adpa);
  }
  *connected = reg::kAdpaCrtHotplugMonitorMask.take(io_.read(adpa)) != 0;
  return status;
}

DisplayStatus IntelDisplayLegacyCrtDetect::detect_gmch(bool* connected) {
  DisplayStatus status = DisplayStatus::Ok;
  const uint32_t tries = io_.platform() == Platform::G45 ? 2 : 1;
  for (uint32_t i = 0; i < tries; ++i) {
    io_.modify(reg::kPortHotplugEn, 0, reg::kCrtHotplugForceDetect);
    if (!io_.wait(reg::kPortHotplugEn, reg::kCrtHotplugForceDetect, 0, kCrtDetectTimeoutUs, 1000)) [[unlikely]] status = DisplayStatus::Timeout;
  }
  const uint32_t stat = io_.read(reg::kPortHotplugStat);
  *connected = (stat & reg::kCrtHotplugMonitorMask.mask()) != reg::kCrtHotplugMonitorNone;
  io_.write(reg::kPortHotplugStat, reg::kCrtHotplugIntStatus);
  return status;
}

DisplayStatus IntelDisplayLegacyCrtDetect::detect_load(IVgaPorts& ports, uint8_t pipe, bool* connected) {
  const Platform p = io_.platform();
  if (!has_vga(io_.chip()) || capabilities(io_.chip()).gmch_hotplug || !(is_gen2(p) || is_gen3(p))) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (connected == nullptr || pipe >= io_.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if ((io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) == 0) [[unlikely]] return DisplayStatus::WrongState;
  const bool routed = ports.decoding_enabled();
  if (!routed && !ports.acquire()) [[unlikely]] return DisplayStatus::Refused;
  const uint32_t saved_bclrpat = io_.read(reg::kBclrpat, pipe);
  io_.write(reg::kBclrpat, kCrtLoadBorderColor, pipe);
  const DisplayStatus status = is_gen2(p) ? load_gen2(ports, pipe, connected) : load_gen3(ports, pipe, connected);
  io_.write(reg::kBclrpat, saved_bclrpat, pipe);
  if (!routed) ports.release();
  return status;
}

DisplayStatus IntelDisplayLegacyCrtDetect::load_gen3(IVgaPorts& ports, uint8_t pipe, bool* connected) {
  const uint32_t conf = io_.read(reg::kTransconf, pipe);
  io_.write(reg::kTransconf, conf | reg::kTransconfForceBorder, pipe);
  io_.post(reg::kTransconf, pipe);
  // The next vblank (no frame counter interrupt is used here): out of the vblank interval if in it, then into it.
  const uint32_t vblank_start = reg::kVblankStartMask.take(io_.read(reg::kTransVblank, pipe)) + 1;
  const bool seen = wait_scanline(io_, pipe, [&](uint32_t line) { return line < vblank_start; }) &&
                    wait_scanline(io_, pipe, [&](uint32_t line) { return line >= vblank_start; });
  if (seen) *connected = (ports.in8(0x300 | kVgaInputStatus0) & kVgaSenseBit) != 0;
  io_.write(reg::kTransconf, conf, pipe);
  return seen ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyCrtDetect::load_gen2(IVgaPorts& ports, uint8_t pipe, bool* connected) {
  const uint32_t vtotal_reg = io_.read(reg::kTransVtotal, pipe);
  const uint32_t vblank_reg = io_.read(reg::kTransVblank, pipe);
  const uint32_t vtotal = reg::kVtotalMask.take(vtotal_reg) + 1;
  const uint32_t vactive = reg::kVactiveMask.take(vtotal_reg) + 1;
  uint32_t vblank_start = reg::kVblankStartMask.take(vblank_reg) + 1;
  const uint32_t vblank_end = reg::kVblankEndMask.take(vblank_reg) + 1;
  // No border: move the blank start to the vsync start, so that the lines between the active area and the sync show the border.
  const bool restore_vblank = vblank_start <= vactive && vblank_end >= vtotal;
  if (restore_vblank) {
    vblank_start = reg::kVsyncStartMask.take(io_.read(reg::kTransVsync, pipe)) + 1;
    io_.write(reg::kTransVblank, reg::kVblankStartMask.place(vblank_start - 1) | reg::kVblankEndMask.place(vblank_end - 1), pipe);
  }
  // The middle of the larger border: the bottom one (active end to blank start) or the top one (blank end to total).
  const uint32_t vsample = vblank_start - vactive >= vtotal - vblank_end ? (vblank_start + vactive) >> 1 : (vtotal + vblank_end) >> 1;
  DisplayStatus status = DisplayStatus::Timeout;
  uint32_t line = 0;
  if (wait_scanline(io_, pipe, [&](uint32_t l) { return l < vactive; }) &&
      wait_scanline(io_, pipe, [&](uint32_t l) { line = l; return l > vsample; })) {
    uint32_t count = 0, detect = 0;
    bool moved = false;
    while (count < kMaxLoadSamples) {
      ++count;
      detect += (ports.in8(0x300 | kVgaInputStatus0) & kVgaSenseBit) != 0;
      if (scanline(io_, pipe) != line) {
        moved = true;
        break;
      }
    }
    if (moved) {
      *connected = uint64_t{detect} * 4 > uint64_t{count} * 3;
      status = DisplayStatus::Ok;
    }
  }
  if (restore_vblank) io_.write(reg::kTransVblank, vblank_reg, pipe);
  return status;
}

}  // namespace hardware::intel_display_legacy
