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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

constexpr uint32_t kVecOddFirstHtotal = 858;   // 525-line NTSC and PAL-M
constexpr uint32_t kHdmi1FifoLevel = 32;
constexpr uint32_t kHdmi1Output = 5;

bool fits(driver::RegisterField field, uint32_t value) { return value <= field.take(~uint32_t{0}); }

bool is_dsi(Encoder encoder) { return encoder == Encoder::Dsi0 || encoder == Encoder::Dsi1; }
bool is_hdmi(Encoder encoder) { return encoder == Encoder::Hdmi0 || encoder == Encoder::Hdmi1; }

}  // namespace

FieldTiming field_timing(const DisplayMode& mode) {
  const uint32_t div = mode.interlaced ? 2 : 1;
  return {mode.vdisplay / div, mode.vsync_start / div, mode.vsync_end / div, mode.vtotal / div};
}

bool mode_is_ordered(const DisplayMode& m) {
  return m.hdisplay != 0 && m.hdisplay <= m.hsync_start && m.hsync_start <= m.hsync_end && m.hsync_end <= m.htotal && m.vdisplay != 0 &&
         m.vdisplay <= m.vsync_start && m.vsync_start <= m.vsync_end && m.vsync_end <= m.vtotal;
}

uint32_t pv_format_for(Encoder encoder) { return encoder == Encoder::Dsi1 ? reg::kPvControlFormatDsiv24 : reg::kPvControlFormat24; }

uint32_t fifo_level(Generation generation, const PixelValveInfo& pv, uint32_t pv_format) {
  const uint32_t depth = pv.fifo_depth;
  if (pv_format == reg::kPvControlFormatDsiv16 || pv_format == reg::kPvControlFormatDsic16) return depth - 12;
  if (pv_format == reg::kPvControlFormatDsiv18) return depth - 14;
  if (generation == Generation::Gen5 && pv.hvs_output == kHdmi1Output) return kHdmi1FifoLevel;
  if (generation == Generation::Gen4) return depth - 19;
  return depth - 18;
}

uint32_t fifo_level_bits(Generation generation, uint32_t level) {
  uint32_t bits = reg::kPvControlFifoLevel.place(level & 0x3f);
  if (generation != Generation::Gen4) bits |= reg::kPv5ControlFifoLevelHigh.place((level >> 6) & 3);
  return bits;
}

const char* pv_status_name(PvStatus status) {
  switch (status) {
    case PvStatus::Ok: return "ok";
    case PvStatus::BadMode: return "mode not representable";
    case PvStatus::NoSuchEncoder: return "pixel valve cannot drive that encoder";
    case PvStatus::Smi: return "SMI output not supported";
  }
  return "?";
}

void PixelValve::reset() {
  regs_.clear_bits32(reg::kPvControl, reg::kPvControlEn);
  regs_.set_bits32(reg::kPvControl, reg::kPvControlFifoClr);
}

struct PixelValve::Plan {
  uint32_t clk_select, rep, hbp, hsync, hfp, hactive, vbp, vsync, vfp, vbp_even, vfp_even, vdisplay, field_delay;
  bool dsi, odd_first;
};

PvStatus PixelValve::plan(const DisplayMode& mode, Encoder encoder, Plan& out) const {
  if (encoder == Encoder::Smi) [[unlikely]] return PvStatus::Smi;
  const Optional<uint8_t> clk_select = clk_select_for(info_, encoder);
  if (!clk_select) [[unlikely]] return PvStatus::NoSuchEncoder;
  if (!mode_is_ordered(mode)) [[unlikely]] return PvStatus::BadMode;

  const uint32_t ppc = info_.pixels_per_clock ? info_.pixels_per_clock : 1;
  const uint32_t rep = (mode.double_clock && !is_hdmi(encoder)) ? 2 : 1;
  const bool vec = encoder == Encoder::Vec;
  const FieldTiming field = field_timing(mode);
  if (field.vdisplay == 0 || field.vsync_start < field.vdisplay || field.vsync_end < field.vsync_start || field.vtotal < field.vsync_end) [[unlikely]]
    return PvStatus::BadMode;

  Plan p{};
  p.clk_select = *clk_select;
  p.rep = rep;
  p.dsi = is_dsi(encoder);
  p.hbp = (mode.htotal - mode.hsync_end) * rep / ppc;
  p.hsync = (mode.hsync_end - mode.hsync_start) * rep / ppc;
  p.hfp = (mode.hsync_start - mode.hdisplay) * rep / ppc;
  p.hactive = mode.hdisplay * rep / ppc;
  p.vbp = field.vtotal - field.vsync_end;
  p.vsync = field.vsync_end - field.vsync_start;
  p.vfp = field.vsync_start - field.vdisplay;
  p.vdisplay = field.vdisplay;
  p.vbp_even = p.vbp;
  p.vfp_even = p.vfp;
  p.odd_first = mode.interlaced && vec && mode.htotal == kVecOddFirstHtotal;
  p.field_delay = mode.interlaced ? mode.htotal * rep / (2 * ppc) + (vec ? 1 : 0) : 0;
  if (mode.interlaced) {
    if (p.odd_first) p.vfp_even += 1;
    else p.vbp += 1;
  }
  if (!fits(reg::kPvHorzaHbp, p.hbp) || !fits(reg::kPvHorzaHsync, p.hsync) || !fits(reg::kPvHorzbHfp, p.hfp) || !fits(reg::kPvHorzbHactive, p.hactive) ||
      !fits(reg::kPvVertaVbp, p.vbp) || !fits(reg::kPvVertaVbp, p.vbp_even) || !fits(reg::kPvVertaVsync, p.vsync) || !fits(reg::kPvVertbVfp, p.vfp_even) ||
      !fits(reg::kPvVertbVactive, p.vdisplay) || !fits(reg::kPvVcontrolOddDelay, p.field_delay) ||
      (uint64_t{mode.hdisplay} * rep > 0xffffffffu)) [[unlikely]]
    return PvStatus::BadMode;
  out = p;
  return PvStatus::Ok;
}

PvStatus PixelValve::check(const DisplayMode& mode, Encoder encoder) const {
  Plan p;
  return plan(mode, encoder, p);
}

PvStatus PixelValve::configure(const DisplayMode& mode, Encoder encoder) {
  Plan p;
  const PvStatus status = plan(mode, encoder, p);
  if (status != PvStatus::Ok) [[unlikely]] return status;
  const Generation generation = chip_.generation;

  // 1
  reset();
  // 2
  regs_.write32(reg::kPvHorza, reg::kPvHorzaHbp.place(p.hbp) | reg::kPvHorzaHsync.place(p.hsync));
  regs_.write32(reg::kPvHorzb, reg::kPvHorzbHfp.place(p.hfp) | reg::kPvHorzbHactive.place(p.hactive));
  // 3, 4
  uint32_t vcontrol = reg::kPvVcontrolContinuous | (generation == Generation::Gen6 ? reg::kPvVcontrolOddTiming : 0) | (p.dsi ? reg::kPvVcontrolDsi : 0);
  if (mode.interlaced) {
    regs_.write32(reg::kPvVertaEven, reg::kPvVertaVbp.place(p.vbp_even) | reg::kPvVertaVsync.place(p.vsync));
    regs_.write32(reg::kPvVertbEven, reg::kPvVertbVfp.place(p.vfp_even) | reg::kPvVertbVactive.place(p.vdisplay));
    vcontrol |= reg::kPvVcontrolInterlace | (p.odd_first ? reg::kPvVcontrolOddFirst : reg::kPvVcontrolOddDelay.place(p.field_delay));
    regs_.write32(reg::kPvVControl, vcontrol);
    regs_.write32(reg::kPvVsyncdEven, p.odd_first ? p.field_delay : 0);
  } else {
    regs_.write32(reg::kPvVControl, vcontrol);
    regs_.write32(reg::kPvVsyncdEven, 0);
  }
  // 5
  regs_.write32(reg::kPvVerta, reg::kPvVertaVbp.place(p.vbp) | reg::kPvVertaVsync.place(p.vsync));
  regs_.write32(reg::kPvVertb, reg::kPvVertbVfp.place(p.vfp) | reg::kPvVertbVactive.place(p.vdisplay));
  // 6
  if (p.dsi) regs_.write32(reg::kPvHactAct, mode.hdisplay * p.rep);
  // 7
  if (generation != Generation::Gen4)
    regs_.update32(reg::kPvMuxCfg, reg::kPvMuxCfgRgbPixelMuxMode.mask(), reg::kPvMuxCfgRgbPixelMuxMode.place(reg::kPvMuxCfgRgbPixelMuxModeNoSwap));
  // 8
  if (generation == Generation::Gen6)
    regs_.write32(reg::kPvPipeInitCtrl, reg::kPvPipeInitCtrlPvInitWidth.place(1) | reg::kPvPipeInitCtrlPvInitIdle.place(1) | reg::kPvPipeInitCtrlPvInitEn);
  // 9
  const uint32_t format = pv_format_for(encoder);
  regs_.write32(reg::kPvControl, reg::kPvControlFifoClr | fifo_level_bits(generation, fifo_level(generation, info_, format)) |
                                     reg::kPvControlFormat.place(format) | reg::kPvControlPixelRep.place(p.rep - 1) | reg::kPvControlClrAtStart |
                                     reg::kPvControlTriggerUnderflow | reg::kPvControlWaitHstart | reg::kPvControlClkSelect.place(p.clk_select));
  return PvStatus::Ok;
}

void PixelValve::enable() { regs_.set_bits32(reg::kPvControl, reg::kPvControlEn); }
void PixelValve::video_on() { regs_.set_bits32(reg::kPvVControl, reg::kPvVcontrolViden); }
void PixelValve::enable_vblank() { regs_.write32(reg::kPvInten, reg::kPvIntVfpStart); }
void PixelValve::disable_vblank() { regs_.write32(reg::kPvInten, 0); }

bool PixelValve::video_off() {
  regs_.clear_bits32(reg::kPvVControl, reg::kPvVcontrolViden);
  const bool cleared = regs_.poll32(reg::kPvVControl, reg::kPvVcontrolViden, 0, time_, kVidenPollUs, kVidenPollIntervalUs);
  time_.delay_us(kAfterVideoOffUs);
  return cleared;
}

bool PixelValve::handle_interrupt() {
  const uint32_t status = regs_.read32(reg::kPvIntstat);
  if (!(status & reg::kPvIntVfpStart)) return false;
  regs_.write32(reg::kPvIntstat, reg::kPvIntVfpStart);
  return true;
}

bool PixelValve::running_for_handover() {
  const uint32_t control = regs_.read32(reg::kPvControl);
  const uint32_t vcontrol = regs_.read32(reg::kPvVControl);
  return (control & reg::kPvControlEn) && (vcontrol & reg::kPvVcontrolViden) && reg::kPvControlClkSelect.take(control) == 0;
}

}  // namespace hardware::vc4_display
