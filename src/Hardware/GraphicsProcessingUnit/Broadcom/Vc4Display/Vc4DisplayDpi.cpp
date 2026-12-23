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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDpi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

using driver::ResourceStatus;
constexpr const char* kClockCore = "core";
constexpr const char* kClockPixel = "pixel";

// 12.12 step 2: FORMAT and ORDER per bus format, indexed by DpiBusFormat.
struct FormatBits {
  uint8_t format, order;
};
constexpr FormatBits kFormats[] = {
    {reg::kDpiFormat18bit666Rgb1, reg::kDpiOrderRgb},   // Default
    {reg::kDpiFormat24bit888Rgb, reg::kDpiOrderRgb},    // Rgb888
    {reg::kDpiFormat24bit888Rgb, reg::kDpiOrderBgr},    // Bgr888
    {reg::kDpiFormat18bit666Rgb2, reg::kDpiOrderRgb},   // Rgb666Padhi
    {reg::kDpiFormat18bit666Rgb1, reg::kDpiOrderRgb},   // Rgb666
    {reg::kDpiFormat16bit565Rgb1, reg::kDpiOrderRgb},   // Rgb565
    {reg::kDpiFormat16bit565Rgb2, reg::kDpiOrderRgb},   // Rgb565Padhi
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == static_cast<uint32_t>(DpiBusFormat::Rgb565Padhi) + 1);

// One sync line outside composite mode: negative inverts it, no polarity switches it off.
uint32_t sync_bits(SyncPolarity polarity, uint32_t invert, uint32_t disable) {
  return polarity == SyncPolarity::Negative ? invert : (polarity == SyncPolarity::None ? disable : 0);
}

}  // namespace

const char* dpi_status_name(DpiStatus status) {
  switch (status) {
    case DpiStatus::Ok: return "ok";
    case DpiStatus::NotPresent: return "DPI block not present";
    case DpiStatus::ClockFailed: return "clock failed";
    case DpiStatus::NotBound: return "DPI not bound";
    case DpiStatus::Interlaced: return "interlaced modes not supported";
    case DpiStatus::BadClock: return "mode has no pixel clock";
  }
  return "?";
}

DpiSync dpi_sync_of(const DisplayMode& mode) {
  DpiSync sync;
  sync.hsync = mode.hsync_negative ? SyncPolarity::Negative : SyncPolarity::Positive;
  sync.vsync = mode.vsync_negative ? SyncPolarity::Negative : SyncPolarity::Positive;
  return sync;
}

uint32_t dpi_control(const DpiPanel& panel, const DpiSync& sync) {
  using namespace reg;
  const uint32_t index = static_cast<uint32_t>(panel.bus_format);
  const FormatBits bits = index < sizeof(kFormats) / sizeof(kFormats[0]) ? kFormats[index] : kFormats[0];
  // 1, 2
  uint32_t value = kDpiEnable | kDpiFormat.place(bits.format) | kDpiOrder.place(bits.order);
  // 3
  if (panel.pixel_data_falling_edge) value |= kDpiPixelClkInvert;
  if (panel.data_enable_low) value |= kDpiOutputEnableInvert;
  // 4
  if (sync.composite) {
    if (sync.composite_negative) value |= kDpiOutputEnableInvert;
  } else {
    value |= kDpiOutputEnableMode;
    value |= sync_bits(sync.hsync, kDpiHsyncInvert, kDpiHsyncDisable);
    value |= sync_bits(sync.vsync, kDpiVsyncInvert, kDpiVsyncDisable);
  }
  return value;
}

Dpi::Dpi(driver::IRegisterSpace& regs, driver::IResourceControl& resources, const driver::PlatformDevice& device, const DpiPanel& panel)
    : regs_(regs), resources_(resources), device_(device), panel_(panel) {}

Dpi::~Dpi() { unbind(); }

DpiStatus Dpi::bind() {
  if (bound_) return DpiStatus::Ok;
  if (resources_.clock_enable(device_, kClockCore) != ResourceStatus::Ok) [[unlikely]] return status_ = DpiStatus::ClockFailed;
  if (!dpi_present(regs_)) [[unlikely]] {
    (void)resources_.clock_disable(device_, kClockCore);
    return status_ = DpiStatus::NotPresent;
  }
  bound_ = true;
  return status_ = DpiStatus::Ok;
}

void Dpi::unbind() {
  if (!bound_) return;
  power_down();
  (void)resources_.clock_disable(device_, kClockCore);
  bound_ = false;
}

DpiStatus Dpi::check(const DisplayMode& mode) const {
  if (mode.interlaced) [[unlikely]] return DpiStatus::Interlaced;
  if (mode.clock_khz == 0) [[unlikely]] return DpiStatus::BadClock;
  return DpiStatus::Ok;
}

bool Dpi::pre_configure(const DisplayMode& mode) {
  if (!bound_) [[unlikely]] {
    status_ = DpiStatus::NotBound;
    return false;
  }
  const DpiStatus checked = check(mode);
  if (checked != DpiStatus::Ok) [[unlikely]] {
    status_ = checked;
    return false;
  }
  if (pixel_clock_on_) power_down();   // a new mode on a running output: its clock restarts at the new rate
  // 1 .. 4: the 0 to 1 edge of ENABLE resets the block, so ENABLE goes low first.
  regs_.write32(reg::kDpiC, 0);
  regs_.write32(reg::kDpiC, dpi_control(panel_, sync_.has_value() ? *sync_ : dpi_sync_of(mode)));
  // 5
  if (resources_.clock_set_rate(device_, kClockPixel, uint64_t{mode.clock_khz} * 1000) != ResourceStatus::Ok ||
      resources_.clock_enable(device_, kClockPixel) != ResourceStatus::Ok) [[unlikely]] {
    regs_.write32(reg::kDpiC, 0);
    status_ = DpiStatus::ClockFailed;
    return false;
  }
  pixel_clock_on_ = true;
  status_ = DpiStatus::Ok;
  return true;
}

void Dpi::power_down() {
  if (!pixel_clock_on_) return;
  (void)resources_.clock_disable(device_, kClockPixel);
  pixel_clock_on_ = false;
}

}  // namespace hardware::vc4_display
