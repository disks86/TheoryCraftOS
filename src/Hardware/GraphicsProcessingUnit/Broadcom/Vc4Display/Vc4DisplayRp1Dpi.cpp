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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dpi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"

namespace hardware::vc4_display {

using namespace rp1reg;

namespace {

constexpr uint32_t masks(uint32_t r, uint32_t g, uint32_t b) { return kDmaImaskR.place(r) | kDmaImaskG.place(g) | kDmaImaskB.place(b); }
constexpr uint32_t outputs(uint32_t r, uint32_t g, uint32_t b) { return kDmaShiftOr.place(r) | kDmaShiftOg.place(g) | kDmaShiftOb.place(b); }
constexpr uint32_t kInputShifts = 0x7fff;   // IR, IG, IB: SHIFT [14:0]

constexpr uint64_t kDividerFloorHz = 100'000'000, kVcoStepHz = 500'000'000;

}  // namespace

bool rp1_dpi_bus_is_bgr(Rp1DpiBus bus) { return bus == Rp1DpiBus::Bgr666_1x18 || bus == Rp1DpiBus::Bgr888_1x24 || bus == Rp1DpiBus::Bgr666_1x24Cpadhi; }

Rp1ColourWords rp1_dpi_colour(Rp1Format framebuffer, Rp1DpiBus bus) {
  Rp1ColourWords w = rp1_input_words(framebuffer, rp1_dpi_bus_is_bgr(bus));
  const uint32_t bpp = w.rgbsz & kDmaRgbszBpp.mask();
  switch (bus) {
    case Rp1DpiBus::Rgb565_1x16:
      if (framebuffer == Rp1Format::Rgb565) {
        // The 16 bits pass straight through.
        w.shift = kDmaShiftIr.place(15) | kDmaShiftIg.place(7) | kDmaShiftIb.place(0) | outputs(19, 9, 0);
        w.imask = masks(0x3fc, 0x3fc, 0);
        w.rgbsz = bpp;
        w.omask = masks(0x3fc, 0x3fc, 0);
      } else {
        // Bits 21:20, 11:10 and 1:0 never reach the pads: green is effectively 3 bits (RGB535).
        w.shift |= outputs(19, 14, 6);
        w.imask &= masks(0x3e0, 0x380, 0x3e0);
        w.rgbsz = kDmaRgbszG.place(5) | bpp;
        w.omask = masks(0x3e0, 0x39c, 0x3e0);
      }
      break;
    case Rp1DpiBus::Rgb666_1x18:
    case Rp1DpiBus::Bgr666_1x18:
      // Effectively RGB444.
      w.shift |= outputs(23, 15, 7);
      w.imask = masks(0x3c0, 0x3c0, 0x3c0);
      w.rgbsz = kDmaRgbszR.place(2) | bpp;
      w.omask = masks(0x330, 0x3c0, 0x3c0);
      break;
    case Rp1DpiBus::Rgb888_1x24:
    case Rp1DpiBus::Bgr888_1x24:
    case Rp1DpiBus::Rgb101010_1x30:
      w.shift |= outputs(29, 19, 9);
      w.omask = masks(0x3fc, 0x3fc, 0x3fc);
      break;
    case Rp1DpiBus::Rgb565_1x24Cpadhi:
      // The legacy Raspberry Pi "mode 3" padding.
      w.shift |= outputs(26, 17, 6);
      w.rgbsz = bpp;
      w.omask = masks(0x3e0, 0x3f0, 0x3e0);
      break;
    case Rp1DpiBus::Rgb666_1x24Cpadhi:
    case Rp1DpiBus::Bgr666_1x24Cpadhi:
      w.shift |= outputs(27, 17, 7);
      w.rgbsz = bpp;
      w.omask = masks(0x3f0, 0x3f0, 0x3f0);
      break;
  }
  static_assert((kDmaShiftIr.mask() | kDmaShiftIg.mask() | kDmaShiftIb.mask()) == kInputShifts);
  return w;
}

Rp1DpiClock rp1_dpi_clock(uint32_t clock_khz) {
  uint64_t pixel = uint64_t{clock_khz} * 1000;
  pixel = pixel < kRp1DpiMinPixelHz ? kRp1DpiMinPixelHz : pixel > kRp1DpiMaxPixelHz ? kRp1DpiMaxPixelHz : pixel;
  uint64_t divider = pixel;
  while (divider < kDividerFloorHz) divider *= 2;   // at most 7 doublings from 1 MHz
  const uint64_t steps = kVcoStepHz / divider + (kVcoStepHz % divider != 0);
  return {pixel, divider, divider * 2 * steps};
}

bool Rp1Dpi::present() { return rp1_video_out_present(video_out_); }

Rp1Status Rp1Dpi::check(const DisplayMode& mode, const Rp1Framebuffer& framebuffer) const {
  if (mode.interlaced) [[unlikely]] return Rp1Status::Interlaced;
  if (mode.clock_khz == 0 || uint64_t{mode.clock_khz} * 1000 > kRp1DpiMaxPixelHz) [[unlikely]] return Rp1Status::BadMode;
  if (!rp1_dma_timing(mode).has_value()) [[unlikely]] return Rp1Status::BadMode;
  if (!rp1_framebuffer_fits(framebuffer, mode)) [[unlikely]] return Rp1Status::BadFramebuffer;
  return Rp1Status::Ok;
}

Rp1Status Rp1Dpi::enable(const DisplayMode& mode, const Rp1Framebuffer& framebuffer) {
  if (running_) [[unlikely]] return Rp1Status::Busy;
  const Rp1Status status = check(mode, framebuffer);
  if (status != Rp1Status::Ok) [[unlikely]] return status;
  const Optional<Rp1DmaTiming> timing = rp1_dma_timing(mode);

  const Rp1DpiClock plan = rp1_dpi_clock(mode.clock_khz);
  if (clocks_.set_pll_core(Rp1Pll::Video, plan.vco_hz) != Rp1ClockStatus::Ok) [[unlikely]] return Rp1Status::ClockFailed;
  uint64_t divider = 0;
  if (clocks_.set_pll_primary(Rp1Pll::Video, plan.divider_hz, &divider) != Rp1ClockStatus::Ok) [[unlikely]] return Rp1Status::ClockFailed;
  if (clocks_.set_rate(Clock::Dpi, ClockSource::PllVideo, divider, plan.pixel_hz) != Rp1ClockStatus::Ok) [[unlikely]] return Rp1Status::ClockFailed;

  rp1_video_out_select(video_out_, Rp1VideoOutUser::Dpi, panel_.pixel_clock_inverted);
  clocks_.enable(Clock::Dpi);
  if (dma_.busy()) (void)dma_.stop(true);   // left running by the firmware

  Rp1DmaSetup setup;
  setup.colour = rp1_dpi_colour(framebuffer.format, panel_.bus);
  setup.timing = timing.value();
  setup.hsync_active_low = mode.hsync_negative;
  setup.vsync_active_low = mode.vsync_negative;
  setup.de_active_low = panel_.de_active_low;
  setup.match_line = 32;   // MATCH stays off: progressive only
  if (!dma_.setup(setup)) [[unlikely]] {
    (void)dma_.stop(true);
    power_off();
    return Rp1Status::Busy;
  }
  dma_.flip(framebuffer.address, framebuffer.pitch);
  mode_ = mode;
  framebuffer_ = framebuffer;
  running_ = true;
  return Rp1Status::Ok;
}

Rp1Status Rp1Dpi::flip(const Rp1Framebuffer& framebuffer) {
  if (!running_) [[unlikely]] return Rp1Status::NotEnabled;
  if (framebuffer.format != framebuffer_.format || !rp1_framebuffer_fits(framebuffer, mode_)) [[unlikely]] return Rp1Status::BadFramebuffer;
  dma_.flip(framebuffer.address, framebuffer.pitch);
  framebuffer_ = framebuffer;
  return Rp1Status::Ok;
}

bool Rp1Dpi::disable(bool poll) {
  if (!running_) return true;
  const bool drained = dma_.stop(poll);
  power_off();
  running_ = false;
  return drained;
}

void Rp1Dpi::power_off() {
  rp1_video_out_power_off(video_out_);
  clocks_.disable(Clock::Dpi);
}

uint32_t Rp1Dpi::interrupt() {
  const uint32_t flags = dma_.interrupt();
  if (flags & kRp1DmaReady) __atomic_fetch_add(&vblanks_, 1, __ATOMIC_ACQ_REL);
  if (flags & kRp1DmaUnderflow) __atomic_fetch_add(&underflows_, 1, __ATOMIC_ACQ_REL);
  return flags;
}

}  // namespace hardware::vc4_display
