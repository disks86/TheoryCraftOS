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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dma.hpp"

namespace hardware::vc4_display {

using namespace rp1reg;

namespace {

// Section 2, "Input formats": per component the MSB in the memory word, the 10-bit mask and the width to scale up from.
constexpr Rp1InputFormat kInputFormats[kRp1FormatCount] = {
    {4, {23, 0x3fc, 0}, {15, 0x3fc, 0}, {7, 0x3fc, 0}},    // XRGB8888
    {4, {23, 0x3fc, 0}, {15, 0x3fc, 0}, {7, 0x3fc, 0}},    // ARGB8888
    {4, {7, 0x3fc, 0}, {15, 0x3fc, 0}, {23, 0x3fc, 0}},    // XBGR8888
    {4, {7, 0x3fc, 0}, {15, 0x3fc, 0}, {23, 0x3fc, 0}},    // ABGR8888
    {3, {23, 0x3fc, 0}, {15, 0x3fc, 0}, {7, 0x3fc, 0}},    // RGB888
    {3, {7, 0x3fc, 0}, {15, 0x3fc, 0}, {23, 0x3fc, 0}},    // BGR888
    {2, {15, 0x3e0, 5}, {10, 0x3f0, 6}, {4, 0x3e0, 5}},    // RGB565
};
static_assert(sizeof(kInputFormats) / sizeof(kInputFormats[0]) == kRp1FormatCount);

constexpr uint32_t kTwelveBits = 0xfff;

// One interval minus one in 12 bits (an empty one gives the all-ones field, as the Raspberry Pi driver writes it); false if it does not fit.
[[nodiscard]] bool interval(uint32_t length, uint32_t* field) {
  if (length > kTwelveBits + 1) [[unlikely]] return false;
  *field = (length - 1u) & kTwelveBits;
  return true;
}

[[nodiscard]] bool pair(uint32_t rows, uint32_t columns, uint32_t* word) {
  uint32_t r = 0, c = 0;
  if (!interval(rows, &r) || !interval(columns, &c)) [[unlikely]] return false;
  *word = kDmaVisibleAreaRowsm1.place(r) | kDmaVisibleAreaColsm1.place(c);
  return true;
}

}  // namespace

const char* rp1_format_name(Rp1Format format) {
  switch (format) {
    case Rp1Format::Xrgb8888: return "XRGB8888";
    case Rp1Format::Argb8888: return "ARGB8888";
    case Rp1Format::Xbgr8888: return "XBGR8888";
    case Rp1Format::Abgr8888: return "ABGR8888";
    case Rp1Format::Rgb888: return "RGB888";
    case Rp1Format::Bgr888: return "BGR888";
    case Rp1Format::Rgb565: return "RGB565";
  }
  return "?";
}

const Rp1InputFormat& rp1_input_format(Rp1Format format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kInputFormats[index < kRp1FormatCount ? index : 0];
}

Rp1ColourWords rp1_input_words(Rp1Format format, bool swap_red_blue) {
  const Rp1InputFormat& f = rp1_input_format(format);
  const Rp1Component& r = swap_red_blue ? f.b : f.r;
  const Rp1Component& b = swap_red_blue ? f.r : f.b;
  Rp1ColourWords words;
  words.shift = kDmaShiftIr.place(r.msb) | kDmaShiftIg.place(f.g.msb) | kDmaShiftIb.place(b.msb);
  words.imask = kDmaImaskR.place(r.mask) | kDmaImaskG.place(f.g.mask) | kDmaImaskB.place(b.mask);
  words.rgbsz = kDmaRgbszR.place(r.size) | kDmaRgbszG.place(f.g.size) | kDmaRgbszB.place(b.size) | kDmaRgbszBpp.place(f.bytes_per_pixel - 1u);
  return words;
}

Optional<Rp1DmaTiming> rp1_dma_timing(const DisplayMode& mode) {
  if (!mode_is_ordered(mode)) [[unlikely]] return {};
  Rp1DmaTiming t;
  const uint32_t hfp = mode.hsync_start - mode.hdisplay, hsync = mode.hsync_end - mode.hsync_start, hbp = mode.htotal - mode.hsync_start;
  const uint32_t vfp = mode.vsync_start - mode.vdisplay, vsync = mode.vsync_end - mode.vsync_start, vbp = mode.vtotal - mode.vsync_start;
  if (!pair(mode.vdisplay, mode.hdisplay, &t.visible_area) || !pair(vsync, hsync, &t.sync_width) || !pair(vbp, hbp, &t.back_porch) ||
      !pair(vfp, hfp, &t.front_porch)) [[unlikely]]
    return {};
  t.enables = kDmaControlHbpEn.place(hbp != 0) | kDmaControlHfpEn.place(hfp != 0) | kDmaControlVbpEn.place(vbp != 0) |
              kDmaControlVfpEn.place(vfp != 0) | kDmaControlHsyncEn.place(hsync != 0) | kDmaControlVsyncEn.place(vsync != 0);
  return t;
}

bool Rp1ScanoutDma::setup(const Rp1DmaSetup& setup) {
  regs_.write32(kDmaImask, setup.colour.imask);
  regs_.write32(kDmaOmask, setup.colour.omask);
  regs_.write32(kDmaShift, setup.colour.shift);
  regs_.write32(kDmaRgbsz, setup.colour.rgbsz);
  regs_.write32(kDmaQos, kDmaQosDqos.place(0) | kDmaQosUlev.place(0xb) | kDmaQosUqos.place(2) | kDmaQosLlev.place(8) | kDmaQosLqos.place(7));
  regs_.write32(kDmaVisibleArea, setup.timing.visible_area);
  regs_.write32(kDmaSyncWidth, setup.timing.sync_width);
  regs_.write32(kDmaBackPorch, setup.timing.back_porch);
  regs_.write32(kDmaFrontPorch, setup.timing.front_porch);
  regs_.write32(kDmaIrqFlags, ~uint32_t{0});
  __atomic_store_n(&events_, 0, __ATOMIC_RELEASE);
  regs_.write32(kDmaIrqEn, kRp1DmaAfifoEmpty | kRp1DmaUnderflow | kRp1DmaReady | (setup.match ? kRp1DmaMatch : 0) |
                               kDmaIrqEnMatchLine.place(setup.match_line));
  const bool idle = (regs_.read32(kDmaStatus) & kRp1DmaBusyMask) == 0;
  uint32_t control = kDmaControlArm.place(idle) | kDmaControlAutoRepeat.place(1) | kDmaControlHighWater.place(kRp1DmaHighWater);
  if (setup.all_enables) {
    control |= kDmaControlHbpEn.mask() | kDmaControlHfpEn.mask() | kDmaControlVbpEn.mask() | kDmaControlVfpEn.mask() | kDmaControlHsyncEn.mask() |
               kDmaControlVsyncEn.mask();
  } else {
    control |= setup.timing.enables | kDmaControlHsyncPol.place(setup.hsync_active_low) | kDmaControlVsyncPol.place(setup.vsync_active_low) |
               kDmaControlDenPol.place(setup.de_active_low);
  }
  regs_.write32(kDmaControl, control);
  return idle;
}

void Rp1ScanoutDma::flip(uint64_t address, uint32_t stride) {
  regs_.write32(kDmaDmaStride, stride);
  set_address(address);
}

void Rp1ScanoutDma::set_address(uint64_t address) {
  regs_.write32(kDmaDmaAddrH, static_cast<uint32_t>(address >> 32));
  regs_.write32(kDmaDmaAddrL, static_cast<uint32_t>(address));
}

uint32_t Rp1ScanoutDma::interrupt() {
  const uint32_t flags = regs_.read32(kDmaIrqFlags);
  if (flags == 0) return 0;
  regs_.write32(kDmaIrqFlags, flags);
  __atomic_fetch_or(&events_, flags, __ATOMIC_ACQ_REL);
  return flags;
}

uint32_t Rp1ScanoutDma::take_events(uint32_t mask) { return __atomic_fetch_and(&events_, ~mask, __ATOMIC_ACQ_REL) & mask; }

bool Rp1ScanoutDma::stop(bool poll) {
  (void)take_events(kRp1DmaAfifoEmpty);
  regs_.update32(kDmaControl, kDmaControlArm.mask() | kDmaControlAutoRepeat.mask(), 0);
  const bool drained = driver::IRegisterSpace::poll(time_, kRp1StopTimeoutUs, 1000, [&] {
    if (poll) (void)interrupt();
    return (__atomic_load_n(&events_, __ATOMIC_ACQUIRE) & kRp1DmaAfifoEmpty) != 0;
  });
  regs_.write32(kDmaIrqEn, 0);
  (void)take_events(~uint32_t{0});
  return drained;
}

bool rp1_framebuffer_fits(const Rp1Framebuffer& framebuffer, const DisplayMode& mode) {
  const uint64_t line = uint64_t{framebuffer.width} * rp1_input_format(framebuffer.format).bytes_per_pixel;
  return static_cast<uint32_t>(framebuffer.format) < kRp1FormatCount && framebuffer.address != 0 && framebuffer.width >= mode.hdisplay &&
         framebuffer.height >= mode.vdisplay && framebuffer.pitch >= line && framebuffer.pitch < (1u << 31) && framebuffer.width != 0;
}

const char* rp1_status_name(Rp1Status status) {
  switch (status) {
    case Rp1Status::Ok: return "ok";
    case Rp1Status::NotPresent: return "VIDEO_OUT not present";
    case Rp1Status::BadMode: return "mode not supported";
    case Rp1Status::Interlaced: return "interlaced DPI needs RP1 PIO";
    case Rp1Status::BadFramebuffer: return "framebuffer does not fit";
    case Rp1Status::ClockFailed: return "clock failed";
    case Rp1Status::Busy: return "engine busy";
    case Rp1Status::NotEnabled: return "output off";
    case Rp1Status::StopTimeout: return "engine did not drain";
    case Rp1Status::PllTimeout: return "D-PHY PLL did not lock";
    case Rp1Status::LaneTimeout: return "DSI lanes not in stop state";
    case Rp1Status::FifoTimeout: return "DSI command FIFOs not empty";
    case Rp1Status::BadMessage: return "bad DSI message";
    case Rp1Status::ReadFailed: return "DSI read failed";
  }
  return "?";
}

void rp1_video_out_select(driver::IRegisterSpace& video_out, Rp1VideoOutUser user, bool pixel_clock_inverted) {
  if (user == Rp1VideoOutUser::Dpi) {
    video_out.write32(kVideoOutMemPd, kVideoOutMemPdVec.mask());
    video_out.write32(kVideoOutTestOverride, kVideoOutTestOverrideVdac.mask());
    video_out.write32(kVideoOutSel, kVideoOutSelPclkInv.place(pixel_clock_inverted));
    video_out.write32(kVideoOutVdacCfg, 0);
    video_out.write32(kVideoOutInte, kVideoOutIntrDpi.mask());
  } else {
    video_out.write32(kVideoOutMemPd, kVideoOutMemPdDpi.mask());
    video_out.write32(kVideoOutTestOverride, 0);
    video_out.write32(kVideoOutSel, kVideoOutSelVdacMux.mask() | kVideoOutSelPadMux.mask());
    video_out.write32(kVideoOutVdacCfg, kRp1VdacVecConfig);
    video_out.write32(kVideoOutInte, kVideoOutIntrVec.mask());
  }
}

void rp1_video_out_power_off(driver::IRegisterSpace& video_out) {
  video_out.write32(kVideoOutInte, 0);
  video_out.write32(kVideoOutVdacCfg, 0);
  video_out.write32(kVideoOutMemPd, kVideoOutMemPdDpi.mask() | kVideoOutMemPdVec.mask());
}

}  // namespace hardware::vc4_display
