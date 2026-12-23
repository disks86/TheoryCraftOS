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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Vec.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"

namespace hardware::vc4_display {

using namespace rp1reg;

namespace {

constexpr int64_t kVdacKhz = 108000;
constexpr uint32_t kMaxWidth = 1020;
constexpr uint32_t kHighWater = 0xe0;
constexpr uint32_t kMatchRow = 32;
constexpr uint32_t kIrqDma = 1u << 0, kIrqDone = 1u << 3, kIrqMatch = 1u << 5;
constexpr uint32_t kStatusBusy = 1u << 0;
constexpr uint64_t kNco443 = 0x0a8262b2cc48c1d1ull;   // 4433618.75 Hz
constexpr uint64_t kNcoPalN = 0x087da5119ce075f7ull;  // 3582056.25 Hz
constexpr uint32_t kNtscJPedestal = 0x00a, kNtscJLuma = 0x9400;

// Floor division and an arithmetic right shift on signed values, whatever the compiler does with >> on a negative number.
int64_t floor_half(int64_t value) { return value >= 0 ? value / 2 : -((-value + 1) / 2); }
int64_t floor_shift(int64_t value, bool shift) { return shift ? floor_half(value) : value; }
int64_t clamp(int64_t value, int64_t low, int64_t high) { return value < low ? low : value > high ? high : value; }

enum class Family : uint8_t { Ntsc, Pal625, Pal525, Vintage };

}  // namespace

bool rp1_vec_mode_valid(const DisplayMode& mode) {
  if (!mode_is_ordered(mode)) [[unlikely]] return false;
  const bool progressive = !mode.interlaced;
  const bool fake = progressive && mode.vtotal >= 500;
  const bool doubled = progressive && !fake;
  const uint64_t vtotal = uint64_t{mode.vtotal} << doubled;
  const uint64_t vdisplay = uint64_t{mode.vdisplay} << doubled;
  const uint64_t clock = mode.clock_khz >> fake;
  if (clock < 6750 || clock > 21600) return false;
  const uint64_t line_clocks = uint64_t{mode.htotal} * vtotal;
  const uint64_t hdisplay = mode.hdisplay;
  // The 525-line 60 Hz system (System M): about 60 Hz, an active line of at most 54 us.
  if (vtotal >= 524 && vtotal <= 526 && vdisplay <= 486 && line_clocks > 32 * clock && line_clocks < 34 * clock && 37 * hdisplay <= 2 * clock) return true;
  // The other systems are 50 Hz.
  if (line_clocks > 39 * clock && line_clocks < 41 * clock) {
    if (vtotal >= 624 && vtotal <= 626 && vdisplay <= 576 && 37 * hdisplay <= 2 * clock) return true;   // 625 lines, 54 us
    if (vtotal == 405 && vdisplay <= 380 && 49 * hdisplay <= 4 * clock) return true;                     // System A, 81.6 us
    if (vtotal == 819 && vdisplay <= 738 && 25 * hdisplay <= clock) return true;                         // System E, 40 us
  }
  return false;
}

Optional<Rp1VecPlan> rp1_vec_plan(const DisplayMode& mode, TvStandard standard, Rp1Format format) {
  if (!rp1_vec_mode_valid(mode)) [[unlikely]] return {};
  Rp1VecPlan p{};
  Family family;
  if (mode.vtotal == 405 || mode.vtotal == 819) {
    family = Family::Vintage;
    p.fake_31khz = false;
    p.system = mode.vtotal == 819 ? Rp1VecSystem::SystemE : Rp1VecSystem::SystemA;
  } else {
    p.fake_31khz = !mode.interlaced && mode.vtotal >= 500;
    const uint32_t lines = mode.vtotal >= 500 ? mode.vtotal >> 1 : mode.vtotal;
    const bool pal = standard == TvStandard::Pal || standard == TvStandard::PalM || standard == TvStandard::Pal60;
    family = lines >= 272 ? Family::Pal625 : pal ? Family::Pal525 : Family::Ntsc;
    const uint32_t base = family == Family::Ntsc ? 0 : family == Family::Pal625 ? 2 : 4;
    p.system = static_cast<Rp1VecSystem>(base + (mode.interlaced ? 1 : 0));   // the table is chosen by the mode's own interlace flag
  }
  const table::Rp1VecMode& t = table::kRp1VecModes[static_cast<uint32_t>(p.system)];

  // Step 2: rate, width, height and padding.
  const int64_t clock = mode.clock_khz >> p.fake_31khz;
  int64_t rate = clock < kVdacKhz / 16 ? 16 : (kVdacKhz + 256) / clock;
  rate = clamp(rate, 4, 16);
  const int64_t de_bgn = t.de_bgn, de_end = t.de_end;
  const int64_t wmax = clamp((de_end - de_bgn) / rate, 0, kMaxWidth);
  const int64_t w = mode.hdisplay < wmax ? mode.hdisplay : wmax;
  const int64_t half_line_period = t.timing[1] >> 16;   // the upper half of DAC_88
  const int64_t ref_mid = (de_bgn + de_end) / rate + 4;   // + 4 for the FIR delay
  const int64_t user_mid = (2 * (int64_t{mode.htotal} - mode.hsync_start) + w) * 2 * half_line_period / (rate * int64_t{mode.htotal});
  const int64_t hpad = clamp(floor_half(wmax - w + ref_mid - user_mid), 0, wmax - w);
  const bool halve = t.interlaced || p.fake_31khz;
  const int64_t max_rows = t.max_rows_per_field;
  int64_t h = floor_shift(mode.vdisplay, halve);
  h = h < max_rows ? h : max_rows;
  const int64_t vpad = clamp(floor_shift(int64_t{mode.vsync_start} - t.ref_vfp, halve) - h, 0, max_rows - h);
  if (w <= 0 || h <= 0) [[unlikely]] return {};

  p.rate = static_cast<uint32_t>(rate);
  p.width = static_cast<uint32_t>(w);
  p.height = static_cast<uint32_t>(h);
  p.wmax = static_cast<uint32_t>(wmax);
  p.hpad_right = static_cast<uint32_t>(hpad);
  p.vpad_bottom = static_cast<uint32_t>(vpad);
  p.field_flip = t.interlaced;
  p.first_field_lower = t.first_field_odd;

  // Step 1: the input format in the VEC's field positions.
  const Rp1InputFormat& in = rp1_input_format(format);
  p.shift = kVecShiftShiftR.place(in.r.msb) | kVecShiftShiftG.place(in.g.msb) | kVecShiftShiftB.place(in.b.msb);
  p.imask = kVecImaskMaskR.place(in.r.mask) | kVecImaskMaskG.place(in.g.mask) | kVecImaskMaskB.place(in.b.mask);
  p.rgbsz = kVecRgbszScaleR.place(in.r.size) | kVecRgbszScaleG.place(in.g.size) | kVecRgbszScaleB.place(in.b.size) |
            kVecRgbszBytesPerPixelMinus1.place(in.bytes_per_pixel - 1u);

  // Steps 3 to 5.
  const table::Rp1VecRate& r = table::kRp1VecRates[rate - 4];
  const auto scaled = [&](uint32_t scale) { return (scale * uint32_t{r.scale_q12} + 2048) >> 12; };
  p.dma_area = kVecDmaAreaColsMinus1.place(static_cast<uint32_t>(w - 1)) | kVecDmaAreaRowsPerFieldMinus1.place(static_cast<uint32_t>(h - 1));
  p.yuv_scaling = kVecYuvScalingU10ScaleY.place(scaled(t.scale_y)) | kVecYuvScalingS10ScaleU.place(scaled(t.scale_u)) |
                  kVecYuvScalingS10ScaleV.place(scaled(t.scale_v));
  p.back_porch = kVecBackPorchHbpMinus1.place(static_cast<uint32_t>(wmax - w - hpad - 1)) |
                 kVecBackPorchVbpMinus1.place(static_cast<uint32_t>(max_rows - h - vpad - 1));
  p.front_porch = kVecFrontPorchHfpMinus1.place(static_cast<uint32_t>(hpad - 1)) | kVecFrontPorchVfpMinus1.place(static_cast<uint32_t>(vpad - 1));
  p.mode = kVecModeHighWater.place(kHighWater) | kVecModeAlign16.place(((static_cast<uint32_t>(w) | mode.hdisplay) & 15) == 0) |
           kVecModeVfpEn.place(vpad > 0) | kVecModeVbpEn.place(max_rows > h + vpad) | kVecModeHfpEn.place(hpad > 0) | kVecModeHbpEn.place(wmax > w + hpad);

  // Step 6: the back end.
  p.dac_80 = kVecDac80U14DeBgn.place(t.de_bgn) | kVecDac80U14DeEnd.place(static_cast<uint32_t>(de_bgn + wmax * rate));
  uint32_t half_lines = t.half_lines_per_field;
  if (half_lines == 524 && (mode.vtotal >> p.fake_31khz) == 263) half_lines += 2;
  const bool ntsc_j = standard == TvStandard::NtscJ && family == Family::Ntsc;
  p.dac_bc = kVecDacBcU11HalfLinesPerField.place(half_lines) | kVecDacBcS11Pedestal.place(ntsc_j ? kNtscJPedestal : t.pedestal);
  p.dac_c8 = kVecDacC8U16ScaleLuma.place(ntsc_j ? kNtscJLuma : t.scale_luma) | kVecDacC8U16ScaleSync.place(t.scale_sync);
  const bool no_colour = standard == TvStandard::Secam || standard == TvStandard::Mono50 || standard == TvStandard::Mono60;
  p.dac_cc = no_colour ? 0 : t.scale_burst_chroma;

  // Steps 7 and 8: the subcarrier and DAC_EC.
  const bool six_two_five = family == Family::Pal625 || family == Family::Vintage;
  uint32_t misc = t.misc;
  p.nco = t.nco_freq;
  if ((standard == TvStandard::Ntsc443 || standard == TvStandard::Pal || standard == TvStandard::Pal60) && !six_two_five) {
    p.nco = kNco443;
    misc &= ~kVecDacEcSeqEn.mask();
  } else if (standard == TvStandard::PalN && six_two_five) {
    p.nco = kNcoPalN;
  }
  p.dac_ec = misc | kVecDacEcInterpRateMinus1.place(r.rate_minus1) | kVecDacEcInterpShiftMinus1.place(r.shift_minus1);

  // Step 9.
  p.irq_enables = kIrqDone | kIrqDma | (p.field_flip ? kIrqMatch | kVecIrqEnablesMatchRow.place(kMatchRow) : 0);
  return p;
}

bool Rp1Vec::present() { return rp1_video_out_present(video_out_); }

Rp1Status Rp1Vec::check(const DisplayMode& mode, const Rp1Framebuffer& framebuffer, TvStandard standard) const {
  if (static_cast<uint32_t>(standard) >= kTvStandardCount) [[unlikely]] return Rp1Status::BadMode;
  if (!rp1_vec_plan(mode, standard, framebuffer.format).has_value()) [[unlikely]] return Rp1Status::BadMode;
  if (!rp1_framebuffer_fits(framebuffer, mode)) [[unlikely]] return Rp1Status::BadFramebuffer;
  return Rp1Status::Ok;
}

Rp1Status Rp1Vec::enable(const DisplayMode& mode, const Rp1Framebuffer& framebuffer, TvStandard standard) {
  if (running_) [[unlikely]] return Rp1Status::Busy;
  const Rp1Status status = check(mode, framebuffer, standard);
  if (status != Rp1Status::Ok) [[unlikely]] return status;
  const Rp1VecPlan plan = rp1_vec_plan(mode, standard, framebuffer.format).value();

  if (clocks_.set_pll_core(Rp1Pll::Video, kRp1VecPllHz) != Rp1ClockStatus::Ok) [[unlikely]] return Rp1Status::ClockFailed;
  uint64_t secondary = 0;
  if (clocks_.set_pll_secondary(Rp1Pll::Video, kRp1VecClockHz, &secondary) != Rp1ClockStatus::Ok) [[unlikely]] return Rp1Status::ClockFailed;
  if (clocks_.set_rate(Clock::Vec, ClockSource::PllVideoSec, secondary, kRp1VecClockHz) != Rp1ClockStatus::Ok) [[unlikely]]
    return Rp1Status::ClockFailed;
  rp1_video_out_select(video_out_, Rp1VideoOutUser::Vec, false);
  clocks_.enable(Clock::Vec);
  if (regs_.read32(kVecStatus) & kStatusBusy) (void)stop(true);   // left running by the firmware

  const table::Rp1VecMode& t = table::kRp1VecModes[static_cast<uint32_t>(plan.system)];
  regs_.write32(kVecImask, plan.imask);
  regs_.write32(kVecShift, plan.shift);
  regs_.write32(kVecRgbsz, plan.rgbsz);
  regs_.write32(kVecApbTimeout, kRp1VecApbTimeout);
  regs_.write32(kVecQos, kVecQosDqos.place(0) | kVecQosUlev.place(8) | kVecQosUqos.place(2) | kVecQosLlev.place(4) | kVecQosLqos.place(7));
  regs_.write32(kVecDmaArea, plan.dma_area);
  regs_.write32(kVecYuvScaling, plan.yuv_scaling);
  regs_.write32(kVecBackPorch, plan.back_porch);
  regs_.write32(kVecFrontPorch, plan.front_porch);
  regs_.write32(kVecMode, plan.mode);
  regs_.write32(kVecDac80, plan.dac_80);
  uint32_t offset = kVecDac84;
  for (const uint32_t word : t.timing) {
    regs_.write32(offset, word);
    offset += 4;
  }
  regs_.write32(kVecDacC0, 0);
  regs_.write32(kVecDacC4, kRp1VecDacC4);
  regs_.write32(kVecDacBc, plan.dac_bc);
  regs_.write32(kVecDacC8, plan.dac_c8);
  regs_.write32(kVecDacCc, plan.dac_cc);
  regs_.write32(kVecDacD0, kRp1VecDacD0);
  regs_.write32(kVecDacD4, static_cast<uint32_t>(plan.nco));
  regs_.write32(kVecDacD8, static_cast<uint32_t>(plan.nco >> 32));
  regs_.write32(kVecDacEc, plan.dac_ec);
  offset = kVecDacDc;
  for (const uint32_t word : kRp1VecFir) {
    regs_.write32(offset, word);
    offset += 4;
  }
  __atomic_store_n(&last_address_, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&lower_field_, plan.first_field_lower, __ATOMIC_RELEASE);
  __atomic_store_n(&events_, 0, __ATOMIC_RELEASE);
  regs_.write32(kVecIrqFlags, ~uint32_t{0});
  regs_.write32(kVecIrqEnables, plan.irq_enables);
  const bool idle = (regs_.read32(kVecStatus) & kStatusBusy) == 0;
  regs_.write32(kVecControl, kVecControlStartArm.place(idle) | kVecControlAutoRepeat.mask());
  if (!idle) [[unlikely]] {
    (void)stop(true);
    power_off();
    return Rp1Status::Busy;
  }
  plan_ = plan;
  mode_ = mode;
  framebuffer_ = framebuffer;
  running_ = true;
  // Field state is set: the first address write starts scanout.
  __atomic_store_n(&last_pitch_, framebuffer.pitch, __ATOMIC_RELEASE);
  (void)flip(framebuffer);
  return Rp1Status::Ok;
}

Rp1Status Rp1Vec::flip(const Rp1Framebuffer& framebuffer) {
  if (!running_) [[unlikely]] return Rp1Status::NotEnabled;
  if (framebuffer.format != framebuffer_.format || !rp1_framebuffer_fits(framebuffer, mode_)) [[unlikely]] return Rp1Status::BadFramebuffer;
  framebuffer_ = framebuffer;
  uint64_t address = framebuffer.address;
  uint32_t stride = framebuffer.pitch;
  __atomic_store_n(&last_pitch_, framebuffer.pitch, __ATOMIC_RELEASE);
  __atomic_store_n(&last_address_, framebuffer.address, __ATOMIC_RELEASE);
  if (plan_.field_flip || plan_.fake_31khz) {
    if (plan_.fake_31khz || __atomic_load_n(&lower_field_, __ATOMIC_ACQUIRE)) address += framebuffer.pitch;   // fake modes always show the odd lines
    stride *= 2;
  }
  regs_.write32(kVecDmaStride, stride);
  write_address(address);
  return Rp1Status::Ok;
}

void Rp1Vec::write_address(uint64_t address) {
  regs_.write32(kVecDmaAddrH, static_cast<uint32_t>(address >> 32));
  regs_.write32(kVecDmaAddrL, static_cast<uint32_t>(address));
}

uint32_t Rp1Vec::interrupt() {
  const uint32_t flags = regs_.read32(kVecIrqFlags);
  if (flags == 0) return 0;
  regs_.write32(kVecIrqFlags, flags);
  __atomic_fetch_or(&events_, flags, __ATOMIC_ACQ_REL);
  if (flags & kIrqDma) __atomic_fetch_add(&vblanks_, 1, __ATOMIC_ACQ_REL);
  if ((flags & kIrqMatch) && plan_.field_flip) {
    const bool lower = !__atomic_load_n(&lower_field_, __ATOMIC_ACQUIRE);
    __atomic_store_n(&lower_field_, lower, __ATOMIC_RELEASE);
    uint64_t address = __atomic_load_n(&last_address_, __ATOMIC_ACQUIRE);
    if (address != 0) {
      if (lower) address += __atomic_load_n(&last_pitch_, __ATOMIC_ACQUIRE);
      write_address(address);
    }
  }
  return flags;
}

bool Rp1Vec::stop(bool poll) {
  __atomic_store_n(&last_address_, 0, __ATOMIC_RELEASE);
  __atomic_fetch_and(&events_, ~kIrqDone, __ATOMIC_ACQ_REL);
  regs_.write32(kVecControl, 0);
  const bool drained = driver::IRegisterSpace::poll(time_, kRp1StopTimeoutUs, 1000, [&] {
    if (poll) (void)interrupt();
    return (__atomic_load_n(&events_, __ATOMIC_ACQUIRE) & kIrqDone) != 0;
  });
  regs_.write32(kVecIrqEnables, 0);
  __atomic_store_n(&events_, 0, __ATOMIC_RELEASE);
  return drained;
}

void Rp1Vec::power_off() {
  rp1_video_out_power_off(video_out_);
  clocks_.disable(Clock::Vec);
}

bool Rp1Vec::disable(bool poll) {
  if (!running_) return true;
  const bool drained = stop(poll);
  power_off();
  running_ = false;
  return drained;
}

}  // namespace hardware::vc4_display
