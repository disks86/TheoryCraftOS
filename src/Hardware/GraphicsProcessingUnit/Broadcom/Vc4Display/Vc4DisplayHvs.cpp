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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"

namespace hardware::vc4_display {

namespace {

// Registers that only the main document gives (section 7.3), not the register companion.
// C0: CFC1 colour matrix i: NL_CSC_CTRL at 0xa000 + 0x3000 i, the 15 coefficients C00..C24 from 0xa008 on.
constexpr uint32_t kCfc1Base = 0xa000;
constexpr uint32_t kCfc1Stride = 0x3000;
constexpr uint32_t kCfc1Coefficients = 0x8;
constexpr uint32_t kCfc1NlCscEnable = uint32_t{1} << 15;
constexpr uint32_t kCfc1Count = 6;
// D0: the plane YCbCr-to-RGB converter sets at 0x200 + 0x40 i.
constexpr uint32_t kPiCmpBase = 0x200;
constexpr uint32_t kPiCmpStride = 0x40;
constexpr uint32_t kPiCmpSets = 8;
constexpr uint32_t kPiCmpRed0 = 0x00, kPiCmpRed1 = 0x04, kPiCmpRedClamp = 0x08, kPiCmpCfg = 0x0c;
constexpr uint32_t kPiCmpGreen0 = 0x10, kPiCmpGreen1 = 0x14, kPiCmpGreenClamp = 0x18;
constexpr uint32_t kPiCmpBlue0 = 0x20, kPiCmpBlue1 = 0x24, kPiCmpBlueClamp = 0x28;
constexpr uint32_t kPiCmpClamp = 0xfff00000;   // HIGH 0xfff, LOW 0
constexpr uint32_t kPiCmpCfgOffsetsFirst = 1;
// Mainline's single (approximately BT.709 limited-range) set, written to all eight sets; this unit writes the Raspberry Pi kernel's six standard sets and
// mainline's values into the two sets no plane selects.
constexpr uint32_t kMainlinePiCmp[6] = {0x1f002566, 0x00003994, 0x18002566, 0xf927eee2, 0x18002566, 0x43d80000};

// GEN6 DISPx_BGND (D0: BGND0 and BGND1). The register companion's D0 expression names a register that does not exist (status file, open gaps).
constexpr uint32_t gen6_bgnd(bool d0, uint32_t x) { return d0 ? reg::kScaler6dDisp0Bgnd0 + 0x40 * x : reg::kScaler6Disp0Bgnd + 0x20 * x; }

constexpr uint32_t kGen6DlistOffset = 0x4000;
constexpr uint32_t kPanicLevel = 2;
constexpr uint32_t kMuxDisabled = 3;
constexpr uint32_t kGen6Dsp1TargetHdmi1 = 0, kGen6Dsp1TargetMoplet = 2;

}  // namespace

const char* hvs_status_name(HvsStatus status) {
  switch (status) {
    case HvsStatus::Ok: return "ok";
    case HvsStatus::WindowTooSmall: return "HVS register window too small";
    case HvsStatus::BadDlistSize: return "display-list size (CXM_SIZE) out of range";
    case HvsStatus::NoDisplay: return "chip has no display";
    case HvsStatus::OutOfDlistMemory: return "no display-list memory for the filter kernels";
  }
  return "?";
}

// --- Free functions

bool assign_fifos(ArrayView<FifoRequest> requests) {
  uint32_t used = 0;
  // Every CRTC that keeps or gives up its FIFO holds it first, so that an enable earlier in output order cannot take a FIFO a running CRTC holds.
  for (const FifoRequest& r : requests) {
    if (r.change == FifoRequest::Change::Enable) continue;
    if (r.fifo < 0) continue;   // a CRTC that stays off, or is off already
    if (static_cast<uint32_t>(r.fifo) >= kFifoCount) [[unlikely]] return false;
    const uint32_t bit = uint32_t{1} << r.fifo;
    if (used & bit) [[unlikely]] return false;
    used |= bit;
  }
  for (const FifoRequest& r : requests)
    if (r.change == FifoRequest::Change::Disable && r.fifo >= 0) used &= ~(uint32_t{1} << r.fifo);

  // Enables in order of HVS output number. At most a handful of CRTCs: a selection walk, no sorting buffer.
  uint8_t new_fifo[16];
  if (requests.size() > 16) [[unlikely]] return false;
  for (uint64_t i = 0; i < requests.size(); ++i) new_fifo[i] = static_cast<uint8_t>(requests[i].fifo < 0 ? 0xff : requests[i].fifo);
  uint32_t done = 0;
  for (;;) {
    int64_t next = -1;
    for (uint64_t i = 0; i < requests.size(); ++i) {
      if (requests[i].change != FifoRequest::Change::Enable || (done & (uint32_t{1} << i))) continue;
      if (next < 0 || requests[i].hvs_output < requests[static_cast<uint64_t>(next)].hvs_output) next = static_cast<int64_t>(i);
    }
    if (next < 0) break;
    const uint64_t i = static_cast<uint64_t>(next);
    done |= uint32_t{1} << i;
    const uint32_t free = requests[i].fifo_mask & ~used & ((uint32_t{1} << kFifoCount) - 1);
    if (free == 0) [[unlikely]] return false;
    const uint32_t fifo = static_cast<uint32_t>(__builtin_ctz(free));
    used |= uint32_t{1} << fifo;
    new_fifo[i] = static_cast<uint8_t>(fifo);
  }
  for (uint64_t i = 0; i < requests.size(); ++i) {
    FifoRequest& r = requests[i];
    const int8_t before = r.fifo;
    if (r.change == FifoRequest::Change::Disable) r.fifo = -1;
    else if (r.change == FifoRequest::Change::Enable) r.fifo = static_cast<int8_t>(new_fifo[i]);
    r.changed = r.fifo != before || r.change == FifoRequest::Change::Disable;
  }
  return true;
}

Optional<uint32_t> ctm_coefficient(uint64_t c) {
  constexpr uint64_t kSign = uint64_t{1} << 63;
  const uint64_t magnitude = c & ~kSign;
  if (magnitude > (uint64_t{1} << 32)) [[unlikely]] return {};
  const uint32_t sign = (c & kSign) ? (uint32_t{1} << 9) : 0;
  const uint32_t value = (magnitude >> 32) != 0 ? 0x1ff : static_cast<uint32_t>((magnitude >> 23) & 0x1ff);
  return sign | value;
}

// --- Bring-up

uint32_t Hvs::dlist_bytes() const { return dlist_.words() * 4; }

HvsStatus Hvs::bring_up(KernelSet kernels) {
  up_ = false;
  if (!chip_.pixel_valve_count && !chip_.writeback_count) [[unlikely]] return HvsStatus::NoDisplay;
  if (regs_.length() < chip_.hvs_window_bytes) [[unlikely]] return HvsStatus::WindowTooSmall;
  uint32_t words = chip_.dlist_words;
  if (chip_.generation == Generation::Gen6) {
    words = regs_.read32(reg::kScaler6CxmSize);
    const uint64_t room = (chip_.hvs_window_bytes - kGen6DlistOffset) / 4;
    if (words > room) [[unlikely]] return HvsStatus::BadDlistSize;
  }
  if (!dlist_.reset(words)) [[unlikely]] return HvsStatus::BadDlistSize;
  if (!lbm_.reset(chip_)) [[unlikely]] return HvsStatus::BadDlistSize;
  upm_.reset();
  kernels_ = kernels;
  kernel_nearest_.reset();
  ctm_fifo_.reset();
  for (uint32_t& count : underruns_) count = 0;

  if (chip_.generation == Generation::Gen6) setup_gen6();
  else setup_gen45();

  // The kernels: fresh allocations at bring-up.
  const Optional<uint32_t> first = dlist_.allocate(table::kKernelWords);
  if (!first) [[unlikely]] return HvsStatus::OutOfDlistMemory;
  kernel_default_ = *first;
  if (kernels == KernelSet::RaspberryPi) {
    kernel_nearest_ = dlist_.allocate(table::kKernelWords);
    if (!kernel_nearest_) [[unlikely]] {
      (void)dlist_.release(kernel_default_);
      return HvsStatus::OutOfDlistMemory;
    }
  }
  const HvsStatus written = write_kernels();
  if (written != HvsStatus::Ok) [[unlikely]] return written;
  write_cob();
  up_ = true;
  return HvsStatus::Ok;
}

HvsStatus Hvs::resume() {
  if (!up_) [[unlikely]] return bring_up(kernels_);
  if (chip_.generation == Generation::Gen6) setup_gen6();
  else setup_gen45();
  const HvsStatus written = write_kernels();
  if (written != HvsStatus::Ok) [[unlikely]] return written;
  write_cob();
  ctm_fifo_.reset();
  return HvsStatus::Ok;
}

HvsStatus Hvs::write_kernels() {
  const ArrayView<const uint32_t> first = kernels_ == KernelSet::RaspberryPi ? ArrayView<const uint32_t>(table::kMitchellKernel)
                                                                              : ArrayView<const uint32_t>(table::kDefaultKernel);
  if (!write_dlist(kernel_default_, first)) [[unlikely]] return HvsStatus::OutOfDlistMemory;
  if (kernel_nearest_ && !write_dlist(*kernel_nearest_, ArrayView<const uint32_t>(table::kNearestKernel))) [[unlikely]] return HvsStatus::OutOfDlistMemory;
  return HvsStatus::Ok;
}

void Hvs::setup_gen45() {
  const bool gen4 = chip_.generation == Generation::Gen4;
  // 7.2 step 4.1
  regs_.set_bits32(reg::kScalerDispctrl, reg::kScalerDispctrlEnable);
  // 4.2: output muxes, 3 = disconnected
  regs_.update32(reg::kScalerDispectrl, reg::kScalerDispectrlDsp2Mux.mask(), reg::kScalerDispectrlDsp2Mux.place(0));
  regs_.update32(reg::kScalerDispctrl, reg::kScalerDispctrlDsp3Mux.mask(), reg::kScalerDispctrlDsp3Mux.place(kMuxDisabled));
  regs_.update32(reg::kScalerDispeoln, reg::kScalerDispeolnDsp4Mux.mask(), reg::kScalerDispeolnDsp4Mux.place(kMuxDisabled));
  regs_.update32(reg::kScalerDispdither, reg::kScalerDispditherDsp5Mux.mask(), reg::kScalerDispditherDsp5Mux.place(kMuxDisabled));
  // 4.3: channel interrupts on, every error/EOF/EOLN/underrun enable off, panic levels 2
  uint32_t set = reg::kScalerDispctrlPanic0.place(kPanicLevel) | reg::kScalerDispctrlPanic1.place(kPanicLevel) |
                 reg::kScalerDispctrlPanic2.place(kPanicLevel);
  uint32_t clear = reg::kScalerDispctrlDmaeirq | reg::kScalerDispctrlScleirq |
                   (gen4 ? (reg::kScalerDispctrlSlvrdeirq | reg::kScalerDispctrlSlvwreirq) : reg::kScaler5DispctrlSlveirq);
  for (uint32_t x = 0; x < kFifoCount; ++x) {
    set |= reg::scaler_dispctrl_dispeirq(x);
    clear |= gen4 ? (reg::scaler_dispctrl_dspeieof(x) | reg::scaler_dispctrl_dspeieoln(x) | reg::scaler_dispctrl_dspeislur(x))
                  : (reg::scaler5_dispctrl_dspeieof(x) | reg::scaler5_dispctrl_dspeieoln(x) | reg::scaler5_dispctrl_dspeislur(x));
  }
  const uint32_t panic = reg::kScalerDispctrlPanic0.mask() | reg::kScalerDispctrlPanic1.mask() | reg::kScalerDispctrlPanic2.mask();
  regs_.update32(reg::kScalerDispctrl, set | clear | panic, set);
}

void Hvs::setup_gen6() {
  const bool is_d0 = d0();
  // 7.3 step 4, 5
  regs_.write32(reg::kScaler6Control, reg::kScaler6ControlHvsEn | reg::kScaler6ControlPfLines.place(8) | reg::kScaler6ControlMaxReqs.place(15));
  regs_.write32(is_d0 ? reg::kScaler6dPriMap0 : reg::kScaler6PriMap0, 0xffffffff);
  regs_.write32(is_d0 ? reg::kScaler6dPriMap1 : reg::kScaler6PriMap1, 0xffffffff);
  if (!is_d0) {
    // Step 6: the six CFC1 matrices.
    for (uint32_t i = 0; i < kCfc1Count; ++i) {
      const uint32_t base = kCfc1Base + kCfc1Stride * i;
      uint32_t offset = base + kCfc1Coefficients;
      for (const auto& row : table::kCfc1Matrices[i])
        for (const uint32_t coefficient : row) {
          regs_.write32(offset, coefficient);
          offset += 4;
        }
      regs_.write32(base, kCfc1NlCscEnable);
    }
  } else {
    // Step 7: the converter sets, index = range * 3 + encoding.
    for (uint32_t i = 0; i < kPiCmpSets; ++i) {
      const uint32_t* set = i < 6 ? table::kD0PlaneCsc[i] : kMainlinePiCmp;
      const uint32_t base = kPiCmpBase + kPiCmpStride * i;
      regs_.write32(base + kPiCmpRed0, set[0]);
      regs_.write32(base + kPiCmpRed1, set[1]);
      regs_.write32(base + kPiCmpRedClamp, kPiCmpClamp);
      regs_.write32(base + kPiCmpCfg, kPiCmpCfgOffsetsFirst);
      regs_.write32(base + kPiCmpGreen0, set[2]);
      regs_.write32(base + kPiCmpGreen1, set[3]);
      regs_.write32(base + kPiCmpGreenClamp, kPiCmpClamp);
      regs_.write32(base + kPiCmpBlue0, set[4]);
      regs_.write32(base + kPiCmpBlue1, set[5]);
      regs_.write32(base + kPiCmpBlueClamp, kPiCmpClamp);
    }
  }
}

void Hvs::write_cob() {
  for (uint32_t x = 0; x < kFifoCount; ++x) {
    if (chip_.generation == Generation::Gen6)
      regs_.write32(reg::scaler6_dispx_cob(d0(), x), reg::kScaler6DispxCobTop.place(chip_.cob_top[x]) | reg::kScaler6DispxCobBase.place(chip_.cob_base[x]));
    else
      regs_.write32(reg::scaler_dispbasex(x), reg::kScalerDispbasexTop.place(chip_.cob_top[x]) | reg::kScalerDispbasexBase.place(chip_.cob_base[x]));
  }
}

// --- Display-list SRAM

bool Hvs::write_dlist(uint32_t word, ArrayView<const uint32_t> words) {
  const uint32_t total = dlist_.words();
  if (word > total || words.size() > total - word) [[unlikely]] return false;
  uint64_t offset = chip_.dlist_offset + uint64_t{word} * 4;
  for (const uint32_t value : words) {
    regs_.write32(offset, value);
    offset += 4;
  }
  return true;
}

bool Hvs::read_dlist(uint32_t word, ArrayView<uint32_t> out) {
  const uint32_t total = dlist_.words();
  if (word > total || out.size() > total - word) [[unlikely]] return false;
  uint64_t offset = chip_.dlist_offset + uint64_t{word} * 4;
  for (uint32_t& value : out) {
    value = regs_.read32(offset);
    offset += 4;
  }
  return true;
}

// --- 12.1

bool Hvs::set_output_mux(uint8_t hvs_output, Optional<uint8_t> fifo, bool writeback) {
  if (fifo && *fifo >= kFifoCount) [[unlikely]] return false;
  switch (chip_.generation) {
    case Generation::Gen4:
      // Only FIFO 2 has a choice: PV1 (DSI1/SMI) or the TXP, which reads FIFO 2 directly.
      if (hvs_output != 2) return hvs_output < 2 && (!fifo || *fifo == hvs_output);
      if (fifo && *fifo == 2)
        regs_.update32(reg::kScalerDispctrl, reg::kScalerDispctrlDsp3Mux.mask(), reg::kScalerDispctrlDsp3Mux.place(writeback ? kMuxDisabled : 2));
      return !fifo || *fifo == 2;
    case Generation::Gen5: {
      const uint32_t value = fifo ? *fifo : kMuxDisabled;
      switch (hvs_output) {
        case 0:
        case 1: return !fifo || *fifo == hvs_output;
        case 2:
          regs_.update32(reg::kScalerDispectrl, reg::kScalerDispectrlDsp2Mux.mask(), reg::kScalerDispectrlDsp2Mux.place(fifo && *fifo == 2 ? 0 : 1));
          return true;
        case 3: regs_.update32(reg::kScalerDispctrl, reg::kScalerDispctrlDsp3Mux.mask(), reg::kScalerDispctrlDsp3Mux.place(value)); return true;
        case 4: regs_.update32(reg::kScalerDispeoln, reg::kScalerDispeolnDsp4Mux.mask(), reg::kScalerDispeolnDsp4Mux.place(value)); return true;
        case 5: regs_.update32(reg::kScalerDispdither, reg::kScalerDispditherDsp5Mux.mask(), reg::kScalerDispditherDsp5Mux.place(value)); return true;
        default: return false;
      }
    }
    case Generation::Gen6:
      if (hvs_output == 1 || hvs_output == 4) {
        if (fifo && *fifo != 1) [[unlikely]] return false;
        if (fifo)
          regs_.update32(reg::kScaler6Control, reg::kScaler6ControlDsp1Target.mask(),
                         reg::kScaler6ControlDsp1Target.place(hvs_output == 1 ? kGen6Dsp1TargetHdmi1 : kGen6Dsp1TargetMoplet));
        return true;
      }
      return (hvs_output == 0 || hvs_output == 2) && (!fifo || *fifo == hvs_output);
  }
  return false;
}

Optional<uint8_t> Hvs::fifo_of_output(uint8_t hvs_output) {
  switch (chip_.generation) {
    case Generation::Gen4:
      if (hvs_output < kFifoCount) return hvs_output;
      return {};
    case Generation::Gen5: {
      uint32_t value = kMuxDisabled;
      switch (hvs_output) {
        case 0:
        case 1: return hvs_output;
        case 2: return reg::kScalerDispectrlDsp2Mux.take(regs_.read32(reg::kScalerDispectrl)) == 0 ? Optional<uint8_t>(uint8_t{2}) : Optional<uint8_t>();
        case 3: value = reg::kScalerDispctrlDsp3Mux.take(regs_.read32(reg::kScalerDispctrl)); break;
        case 4: value = reg::kScalerDispeolnDsp4Mux.take(regs_.read32(reg::kScalerDispeoln)); break;
        case 5: value = reg::kScalerDispditherDsp5Mux.take(regs_.read32(reg::kScalerDispdither)); break;
        default: return {};
      }
      if (value >= kFifoCount) return {};
      return static_cast<uint8_t>(value);
    }
    case Generation::Gen6:
      if (hvs_output == 0) return uint8_t{0};
      if (hvs_output == 1 || hvs_output == 3 || hvs_output == 4) return uint8_t{1};
      if (hvs_output == 2) return uint8_t{2};
      return {};
  }
  return {};
}

// --- 12.2

bool Hvs::enable_channel(uint32_t fifo, uint32_t list_head, const ChannelMode& mode) {
  if (fifo >= kFifoCount || mode.width == 0 || mode.height == 0) [[unlikely]] return false;
  if (list_head >= dlist_.words()) [[unlikely]] return false;
  switch (chip_.generation) {
    case Generation::Gen4:
    case Generation::Gen5: {
      const bool gen4 = chip_.generation == Generation::Gen4;
      const driver::RegisterField width = gen4 ? reg::kScalerDispctrlxWidth : reg::kScaler5DispctrlxWidth;
      const driver::RegisterField height = gen4 ? reg::kScalerDispctrlxHeight : reg::kScaler5DispctrlxHeight;
      if (mode.width > width.take(~uint32_t{0}) || mode.height > height.take(~uint32_t{0})) [[unlikely]] return false;
      regs_.write32(reg::scaler_displistx(fifo), list_head);
      const uint32_t control = reg::scaler_dispctrlx(fifo);
      regs_.write32(control, 0);
      regs_.write32(control, reg::kScalerDispctrlxReset);
      regs_.write32(control, 0);
      const uint32_t oneshot = mode.oneshot ? (gen4 ? reg::kScalerDispctrlxOneshot : reg::kScaler5DispctrlxOneshot) : 0;
      regs_.write32(control, reg::kScalerDispctrlxEnable | width.place(mode.width) | height.place(mode.height) | oneshot);
      const uint32_t interlace = mode.interlaced ? reg::kScalerDispbkgndInterlace : 0;
      if (gen4)
        regs_.update32(reg::scaler_dispbkgndx(fifo), reg::kScalerDispbkgndAutohs | reg::kScalerDispbkgndGamma | reg::kScalerDispbkgndInterlace,
                       reg::kScalerDispbkgndAutohs | reg::kScalerDispbkgndGamma | interlace);
      else
        regs_.update32(reg::scaler_dispbkgndx(fifo), reg::kScaler5DispbkgndBck2bck | reg::kScalerDispbkgndInterlace, interlace);
      if (gen4) (void)load_gamma(fifo, {}, {}, {});
      return true;
    }
    case Generation::Gen6: {
      if (mode.width - 1 > reg::kScaler6DispxCtrl0Fwidth.take(~uint32_t{0}) || mode.height - 1 > reg::kScaler6DispxCtrl0Lines.take(~uint32_t{0}) ||
          list_head > reg::kScaler6DispxLptrsHeade.take(~uint32_t{0})) [[unlikely]]
        return false;
      const bool is_d0 = d0();
      regs_.write32(reg::scaler6_dispx_lptrs(is_d0, fifo), reg::kScaler6DispxLptrsHeade.place(list_head));
      regs_.write32(reg::scaler6_dispx_ctrl0(is_d0, fifo), reg::kScaler6DispxCtrl0Reset);
      regs_.update32(reg::scaler6_dispx_ctrl1(is_d0, fifo), reg::kScaler6DispxCtrl1Intlace, mode.interlaced ? reg::kScaler6DispxCtrl1Intlace : 0);
      regs_.write32(reg::scaler6_dispx_ctrl0(is_d0, fifo), reg::kScaler6DispxCtrl0Enb | reg::kScaler6DispxCtrl0Fwidth.place(mode.width - 1) |
                                                                 reg::kScaler6DispxCtrl0Lines.place(mode.height - 1) |
                                                                 (mode.oneshot ? reg::kScaler6DispxCtrl0Oneshot : 0));
      return true;
    }
  }
  return false;
}

bool Hvs::disable_channel(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return false;
  if (chip_.generation == Generation::Gen6) {
    const uint32_t control = reg::scaler6_dispx_ctrl0(d0(), fifo);
    regs_.set_bits32(control, reg::kScaler6DispxCtrl0Reset);
    regs_.clear_bits32(control, reg::kScaler6DispxCtrl0Enb);
    return reg::kScaler6DispxStatusMode.take(regs_.read32(reg::scaler6_dispx_status(d0(), fifo))) == reg::kScaler6DispxStatusModeDisabled;
  }
  const uint32_t control = reg::scaler_dispctrlx(fifo);
  if (regs_.read32(control) & reg::kScalerDispctrlxEnable) {
    regs_.write32(control, reg::kScalerDispctrlxReset);
    regs_.write32(control, 0);
  }
  const uint32_t status = regs_.read32(reg::scaler_dispstatx(fifo));
  return reg::kScalerDispstatxMode.take(status) == reg::kScalerDispstatxModeDisabled && (status & reg::kScalerDispstatxEmpty) &&
         !(status & reg::kScalerDispstatxFull);
}

bool Hvs::channel_enabled(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return false;
  if (chip_.generation == Generation::Gen6) return regs_.read32(reg::scaler6_dispx_ctrl0(d0(), fifo)) & reg::kScaler6DispxCtrl0Enb;
  return regs_.read32(reg::scaler_dispctrlx(fifo)) & reg::kScalerDispctrlxEnable;
}

// --- 10.5

void Hvs::set_list_head(uint32_t fifo, uint32_t word) {
  if (fifo >= kFifoCount) [[unlikely]] return;
  if (chip_.generation == Generation::Gen6) regs_.update32(reg::scaler6_dispx_lptrs(d0(), fifo), reg::kScaler6DispxLptrsHeade.mask(), reg::kScaler6DispxLptrsHeade.place(word));
  else regs_.write32(reg::scaler_displistx(fifo), word);
}

uint32_t Hvs::active_list(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return ~uint32_t{0};
  if (chip_.generation == Generation::Gen6) return reg::kScaler6DispxDlLact.take(regs_.read32(reg::scaler6_dispx_dl(d0(), fifo)));
  return regs_.read32(reg::scaler_displactx(fifo));
}

void Hvs::set_background_fill(uint32_t fifo, bool needs_fill) {
  if (fifo >= kFifoCount) [[unlikely]] return;
  if (chip_.generation == Generation::Gen6) {
    const uint32_t control = reg::scaler6_dispx_ctrl1(d0(), fifo);
    regs_.update32(control, reg::kScaler6DispxCtrl1Bgenb, needs_fill ? reg::kScaler6DispxCtrl1Bgenb : 0);
    // Black, as Linux uses (C0 A/R/G/B; D0 BGND0/BGND1).
    regs_.write32(gen6_bgnd(d0(), fifo), 0);
    if (d0()) regs_.write32(gen6_bgnd(true, fifo) + 4, 0);
    return;
  }
  regs_.set_bits32(reg::scaler_dispbkgndx(fifo), reg::kScalerDispbkgndFill);
}

// --- 11

bool Hvs::load_gamma(uint32_t fifo, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue) {
  if (chip_.generation != Generation::Gen4 || fifo >= kFifoCount) [[unlikely]] return false;
  const bool identity = red.empty() && green.empty() && blue.empty();
  if (!identity && (red.size() != kGammaEntries || green.size() != kGammaEntries || blue.size() != kGammaEntries)) [[unlikely]] return false;
  regs_.write32(reg::kScalerGamaddr, reg::kScalerGamaddrAutoinc | (fifo * 3 * kGammaEntries));
  const ArrayView<const uint16_t> channels[3] = {red, green, blue};
  for (const ArrayView<const uint16_t>& channel : channels) {
    for (uint32_t i = 0; i < kGammaEntries; ++i) regs_.write32(reg::kScalerGamdata, identity ? i : gamma_entry(channel[i]));
  }
  return true;
}

void Hvs::set_gamma_enabled(uint32_t fifo, bool enabled) {
  if (chip_.generation != Generation::Gen4 || fifo >= kFifoCount) [[unlikely]] return;
  regs_.update32(reg::scaler_dispbkgndx(fifo), reg::kScalerDispbkgndGamma, enabled ? reg::kScalerDispbkgndGamma : 0);
}

bool Hvs::set_ctm(uint32_t fifo, ArrayView<const uint64_t> m) {
  if (chip_.generation != Generation::Gen4 || fifo >= kFifoCount || m.size() != 9) [[unlikely]] return false;
  if (ctm_fifo_ && *ctm_fifo_ != fifo) [[unlikely]] return false;
  uint32_t c[9];
  for (uint32_t i = 0; i < 9; ++i) {
    const Optional<uint32_t> value = ctm_coefficient(m[i]);
    if (!value) [[unlikely]] return false;
    c[i] = *value;
  }
  regs_.write32(reg::kScalerOledcoef2, reg::kScalerOledcoef2RToR.place(c[0]) | reg::kScalerOledcoef2RToG.place(c[3]) | reg::kScalerOledcoef2RToB.place(c[6]));
  regs_.write32(reg::kScalerOledcoef1, reg::kScalerOledcoef1GToR.place(c[1]) | reg::kScalerOledcoef1GToG.place(c[4]) | reg::kScalerOledcoef1GToB.place(c[7]));
  regs_.write32(reg::kScalerOledcoef0, reg::kScalerOledcoef0BToR.place(c[2]) | reg::kScalerOledcoef0BToG.place(c[5]) | reg::kScalerOledcoef0BToB.place(c[8]));
  regs_.write32(reg::kScalerOledoffs, reg::kScalerOledoffsDispfifo.place(fifo + 1));
  ctm_fifo_ = static_cast<uint8_t>(fifo);
  return true;
}

void Hvs::disable_ctm(uint32_t fifo) {
  if (!ctm_fifo_ || *ctm_fifo_ != fifo) return;
  regs_.write32(reg::kScalerOledoffs, reg::kScalerOledoffsDispfifo.place(reg::kScalerOledoffsDispfifoDisabled));
  ctm_fifo_.reset();
}

// --- 14

uint32_t Hvs::underrun_enable_bit(uint32_t fifo) const {
  return chip_.generation == Generation::Gen4 ? reg::scaler_dispctrl_dspeislur(fifo) : reg::scaler5_dispctrl_dspeislur(fifo);
}

void Hvs::mask_underrun(uint32_t fifo) {
  if (chip_.generation == Generation::Gen6 || fifo >= kFifoCount) return;
  regs_.clear_bits32(reg::kScalerDispctrl, underrun_enable_bit(fifo));
}

void Hvs::unmask_underrun(uint32_t fifo) {
  if (chip_.generation == Generation::Gen6 || fifo >= kFifoCount) return;
  regs_.write32(reg::kScalerDispstat, reg::scaler_dispstat_euflow(fifo));
  regs_.set_bits32(reg::kScalerDispctrl, underrun_enable_bit(fifo));
}

uint32_t Hvs::handle_interrupt(uint32_t* end_of_frame) {
  if (end_of_frame) *end_of_frame = 0;
  if (chip_.generation == Generation::Gen6) return 0;
  const uint32_t status = regs_.read32(reg::kScalerDispstat);
  const uint32_t control = regs_.read32(reg::kScalerDispctrl);
  uint32_t underran = 0, disable = 0, ack = 0, eof = 0;
  for (uint32_t x = 0; x < kFifoCount; ++x) {
    const uint32_t enable = underrun_enable_bit(x);
    const bool hit = (status & reg::scaler_dispstat_euflow(x)) && (control & enable);
    disable |= hit ? enable : 0;
    underran |= uint32_t{hit} << x;
    underruns_[x] += hit;
    eof |= uint32_t{(status & reg::scaler_dispstat_eof(x)) != 0} << x;
    ack |= status & reg::scaler_dispstat_irqmask(x);
  }
  if (disable) regs_.clear_bits32(reg::kScalerDispctrl, disable);
  if (ack) regs_.write32(reg::kScalerDispstat, ack);
  if (end_of_frame) *end_of_frame = eof;
  return underran;
}

uint32_t Hvs::take_interrupt_status() {
  if (chip_.generation == Generation::Gen6) return 0;
  const uint32_t status = regs_.read32(reg::kScalerDispstat);
  uint32_t ack = 0;
  for (uint32_t x = 0; x < kFifoCount; ++x) ack |= status & reg::scaler_dispstat_irqmask(x);
  if (ack) regs_.write32(reg::kScalerDispstat, ack);
  return ack;
}

uint32_t Hvs::apply_interrupt_status(uint32_t status, uint32_t* end_of_frame) {
  if (end_of_frame) *end_of_frame = 0;
  if (chip_.generation == Generation::Gen6 || status == 0) return 0;
  const uint32_t control = regs_.read32(reg::kScalerDispctrl);
  uint32_t underran = 0, disable = 0, eof = 0;
  for (uint32_t x = 0; x < kFifoCount; ++x) {
    const uint32_t enable = underrun_enable_bit(x);
    const bool hit = (status & reg::scaler_dispstat_euflow(x)) && (control & enable);
    disable |= hit ? enable : 0;
    underran |= uint32_t{hit} << x;
    underruns_[x] += hit;
    eof |= uint32_t{(status & reg::scaler_dispstat_eof(x)) != 0} << x;
  }
  if (disable) regs_.clear_bits32(reg::kScalerDispctrl, disable);
  if (end_of_frame) *end_of_frame = eof;
  return underran;
}

void Hvs::set_eof_interrupt(uint32_t fifo, bool enabled) {
  if (chip_.generation == Generation::Gen6 || fifo >= kFifoCount) [[unlikely]] return;
  const uint32_t bit = chip_.generation == Generation::Gen4 ? reg::scaler_dispctrl_dspeieof(fifo) : reg::scaler5_dispctrl_dspeieof(fifo);
  regs_.update32(reg::kScalerDispctrl, bit, enabled ? bit : 0);
}

// --- 12.5

uint32_t Hvs::frame_count(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return 0;
  switch (chip_.generation) {
    case Generation::Gen4:
      if (fifo == 2) return reg::kScalerDispstat2Frcnt2.take(regs_.read32(reg::kScalerDispstat2));
      return (fifo == 0 ? reg::kScalerDispstat1Frcnt0 : reg::kScalerDispstat1Frcnt1).take(regs_.read32(reg::kScalerDispstat1));
    case Generation::Gen5:
      if (fifo == 2) return reg::kScaler5Dispstat2Frcnt2.take(regs_.read32(reg::kScalerDispstat2));
      return (fifo == 0 ? reg::kScaler5Dispstat1Frcnt0 : reg::kScaler5Dispstat1Frcnt1).take(regs_.read32(reg::kScalerDispstat1));
    case Generation::Gen6: return reg::kScaler6DispxStatusFrcnt.take(regs_.read32(reg::scaler6_dispx_status(d0(), fifo)));
  }
  return 0;
}

uint32_t Hvs::cob_size(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return 0;
  uint32_t top = 0, base = 0;
  if (chip_.generation == Generation::Gen6) {
    const uint32_t value = regs_.read32(reg::scaler6_dispx_cob(d0(), fifo));
    top = reg::kScaler6DispxCobTop.take(value);
    base = reg::kScaler6DispxCobBase.take(value);
  } else {
    const uint32_t value = regs_.read32(reg::scaler_dispbasex(fifo));
    top = reg::kScalerDispbasexTop.take(value);
    base = reg::kScalerDispbasexBase.take(value);
  }
  top &= ~3u;
  base &= ~3u;
  if (top < base) [[unlikely]] return 0;   // a COB the firmware or a fault left inverted: no estimate
  return top - base + 4;
}

ScanoutPosition Hvs::scanout_position(uint32_t fifo, const ScanoutMode& mode, bool in_vblank_interrupt) {
  ScanoutPosition position;
  if (fifo >= kFifoCount || mode.crtc_hdisplay == 0) [[unlikely]] return position;
  uint32_t line = 0;
  if (chip_.generation == Generation::Gen6) line = reg::kScaler6DispxStatusYline.take(regs_.read32(reg::scaler6_dispx_status(d0(), fifo)));
  else line = reg::kScalerDispstatxLine.take(regs_.read32(reg::scaler_dispstatx(fifo)));
  int32_t vpos = static_cast<int32_t>(line);
  int32_t hpos = 0;
  if (mode.interlaced) {
    vpos /= 2;
    if (frame_count(fifo) & 1) hpos += static_cast<int32_t>(mode.crtc_htotal / 2);
  }
  const uint32_t fifo_lines = cob_size(fifo) / mode.crtc_hdisplay;
  if (fifo_lines == 0) return position;
  position.valid = true;
  if (vpos > static_cast<int32_t>(fifo_lines)) {
    position.vpos = vpos - static_cast<int32_t>(fifo_lines + 1);
    position.hpos = hpos;
    return position;
  }
  position.in_vblank = true;
  position.vpos = in_vblank_interrupt ? -static_cast<int32_t>(mode.crtc_vtotal - mode.crtc_vdisplay) : 0;
  position.hpos = 0;
  return position;
}

}  // namespace hardware::vc4_display
