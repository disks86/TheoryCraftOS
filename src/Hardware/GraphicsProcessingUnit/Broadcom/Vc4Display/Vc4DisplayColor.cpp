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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayColor.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

// Registers of Vc4Display.Downstream.md section 1 (the register companion lists mainline's registers only).
constexpr uint32_t kGen5GammaBase = 0x2000, kGen5GammaStride = 0x400;
constexpr uint32_t kD0GammaBase = 0x8800, kD0GammaStride = 0x200;
constexpr uint32_t kComponentBytes = kPwlPoints * 8;
constexpr reg::Field kPwlX{20, 12};
constexpr reg::Field kPwlC{0, 16};
constexpr reg::Field kPwlGrad{0, 12};
constexpr uint32_t kPwlWord0Mask = 0xfff0ffffu;   // X | C
constexpr uint32_t kPwlWord1Mask = 0x00000fffu;   // GRAD

constexpr uint32_t gen5_oledoffs(uint32_t x) { return 0x080 + 0x10 * x; }
constexpr uint32_t gen5_oledcoef(uint32_t n, uint32_t x) { return 0x084 + 4 * n + 0x10 * x; }   // n = 0, 1, 2
constexpr uint32_t kGen5OledoffsEnb = uint32_t{1} << 28;

constexpr uint32_t kCtrl1CscEn = uint32_t{1} << 2;     // DISPx_CTRL1.CSC_EN
constexpr uint32_t cfc2(uint32_t x) { return 0x8000 + 0x200 * x; }
constexpr uint32_t kCfc2NlCscCtrl = 0x0, kCfc2MaLshf = 0x4, kCfc2MaCoeff = 0x8;
constexpr uint32_t kCfc2MaEn = uint32_t{1} << 15;
constexpr uint32_t d0_csc(uint32_t x) { return 0x400 + 0x40 * x; }
constexpr uint32_t kD0CscCfg = 0xc;
constexpr reg::Field kD0Mat0Ry{0, 16};
constexpr reg::Field kD0Mat1Gu{16, 16};
constexpr reg::Field kD0Mat1Bv{0, 16};
constexpr uint32_t kD0Clamp = 0xfff00000u;            // HIGH 0xfff, LOW 0
constexpr uint32_t kDitherGamma = 0x500;
constexpr uint32_t dithergamma_gamma(uint32_t x) { return uint32_t{1} << (7 + 8 * x); }
constexpr uint32_t dithergamma_csc(uint32_t x) { return uint32_t{1} << (6 + 8 * x); }

constexpr uint64_t kSign = uint64_t{1} << 63;
constexpr uint64_t kOne = uint64_t{1} << 32;
// The diagonal of the identity matrix in S31.32.
constexpr uint64_t kIdentity[9] = {kOne, 0, 0, 0, kOne, 0, 0, 0, kOne};

// About 10 ms of 200 ns tries: bounds the GEN5 retry when no time passes between tries.
constexpr uint32_t kMaxTries = 50000;
constexpr uint64_t kWordTimeoutUs = 10'000;
constexpr uint32_t kVblankRetries = 10;

}  // namespace

const char* color_status_name(ColorStatus status) {
  switch (status) {
    case ColorStatus::Ok: return "ok";
    case ColorStatus::Unsupported: return "not supported by this generation";
    case ColorStatus::BadArgument: return "bad argument";
    case ColorStatus::OutOfRange: return "coefficient out of range";
    case ColorStatus::Conflict: return "gamma and matrix together";
    case ColorStatus::Retrying: return "gamma load retried at vblank";
    case ColorStatus::GaveUp: return "gamma load failed";
  }
  return "unknown";
}

void pwl_linear(ArrayView<PwlPoint> out) {
  for (uint32_t i = 0; i < out.size() && i < kPwlPoints; ++i) {
    out[i].word0 = kPwlX.place(i << 8) | kPwlC.place(i << 12);
    out[i].word1 = kPwlGrad.place(1u << 8);
  }
}

bool pwl_from_lut(ArrayView<const uint16_t> lut, ArrayView<PwlPoint> out) {
  const uint64_t n = lut.size();
  if (n < 2 * kPwlPoints || n % kPwlPoints != 0 || out.size() < kPwlPoints) [[unlikely]] return false;
  const uint32_t step = static_cast<uint32_t>(n / kPwlPoints);
  for (uint32_t i = 0; i < kPwlPoints; ++i) {
    const uint32_t start = lut[i * step] >> 4;
    uint32_t end = lut[(i + 1) * step - 1] >> 4;
    end = end < start ? start : end;   // no negative slopes
    uint32_t grad = ((end - start) << 4) / (step - 1);
    grad = grad > 0xfff ? 0xfff : grad;   // the field's 4.8 maximum (a slope the document's formula can exceed with a 32-entry LUT)
    out[i].word0 = kPwlX.place(i << 8) | kPwlC.place(start << 4);
    out[i].word1 = kPwlGrad.place(grad);
  }
  return true;
}

uint32_t ctm_twos_complement(uint64_t c, uint32_t bits, uint32_t fraction_bits) {
  const uint64_t magnitude = c & ~kSign;
  const uint64_t max = (uint64_t{1} << (bits - 1)) - 1;
  uint64_t value = magnitude >> (32 - fraction_bits);
  value = value > max ? max : value;
  const uint64_t field = (uint64_t{1} << bits) - 1;
  return static_cast<uint32_t>(((c & kSign) ? (0 - value) : value) & field);
}

uint32_t OutputColor::next_random() {
  random_ ^= random_ << 13;
  random_ ^= random_ >> 17;
  random_ ^= random_ << 5;
  return random_;
}

bool OutputColor::write_checked(uint32_t offset, uint32_t value, uint32_t mask, uint32_t fifo, uint32_t park_line) {
  const uint64_t deadline = time_.now_us() + kWordTimeoutUs;
  for (uint32_t attempt = 0; attempt < kMaxTries; ++attempt) {
    regs_.write32(offset, value);
    if ((regs_.read32(offset) & mask) == (value & mask)) return true;
    if (time_.now_us() >= deadline) break;
    const uint32_t status = regs_.read32(reg::scaler_dispstatx(fifo));
    if ((status & reg::kScalerDispstatxFull) && reg::kScalerDispstatxLine.take(status) <= park_line) {
      time_.delay_us(50 + next_random() % 51);   // parked in the COB: wait for the line to move
    } else {
      // A random 0 to 200 ns, so that retries do not stay in step with the scanout: 0 to 3 status reads (no time source counts nanoseconds).
      for (uint32_t spin = next_random() & 3; spin != 0; --spin) (void)regs_.read32(reg::scaler_dispstatx(fifo));
    }
  }
  return false;
}

bool OutputColor::load_gen5(uint32_t fifo, uint32_t hdisplay) {
  const uint32_t park_line = hdisplay ? hvs_.cob_size(fifo) / hdisplay : 0;
  const uint32_t base = kGen5GammaBase + kGen5GammaStride * fifo;
  for (uint32_t c = 0; c < components(fifo); ++c) {
    for (uint32_t i = 0; i < kPwlPoints; ++i) {
      const uint32_t at = base + c * kComponentBytes + i * 8;
      const PwlPoint& p = tables_[fifo][c][i];
      if (!write_checked(at, p.word0, kPwlWord0Mask, fifo, park_line)) [[unlikely]] return false;
      if (!write_checked(at + 4, p.word1, kPwlWord1Mask, fifo, park_line)) [[unlikely]] return false;
    }
  }
  return true;
}

void OutputColor::load_d0(uint32_t fifo) {
  const uint32_t base = kD0GammaBase + kD0GammaStride * fifo;
  for (uint32_t c = 0; c < components(fifo); ++c) {
    for (uint32_t i = 0; i < kPwlPoints; ++i) {
      const uint32_t at = base + c * kComponentBytes + i * 8;
      regs_.write32(at, tables_[fifo][c][i].word0);
      regs_.write32(at + 4, tables_[fifo][c][i].word1);
    }
  }
}

void OutputColor::update_d0_enables(uint32_t fifo) {
  regs_.update32(kDitherGamma, dithergamma_gamma(fifo) | dithergamma_csc(fifo),
                 (gamma_on_[fifo] ? dithergamma_gamma(fifo) : 0) | (ctm_on_[fifo] ? dithergamma_csc(fifo) : 0));
  regs_.update32(reg::scaler6_dispx_ctrl1(true, fifo), kCtrl1CscEn, (gamma_on_[fifo] || ctm_on_[fifo]) ? kCtrl1CscEn : 0);
}

ColorStatus OutputColor::set_gamma(uint32_t fifo, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue,
                                   uint32_t hdisplay) {
  const Generation generation = hvs_.generation();
  const bool d0 = hvs_.d0();
  if (generation == Generation::Gen4 || (generation == Generation::Gen6 && !d0)) return ColorStatus::Unsupported;
  if (fifo >= kFifoCount) [[unlikely]] return ColorStatus::BadArgument;
  const bool linear = red.empty() && green.empty() && blue.empty();
  if (!linear && (red.size() != green.size() || red.size() != blue.size())) [[unlikely]] return ColorStatus::BadArgument;
  if (d0 && !linear && ctm_on_[fifo]) [[unlikely]] return ColorStatus::Conflict;
  // Components in register order B, G, R, then A (channel 2 only, linear).
  PwlPoint table[4][kPwlPoints];
  const ArrayView<const uint16_t> luts[3] = {blue, green, red};
  for (uint32_t c = 0; c < 4; ++c) {
    if (linear || c == 3) {
      pwl_linear(table[c]);
    } else if (!pwl_from_lut(luts[c], table[c])) [[unlikely]] {
      return ColorStatus::BadArgument;
    }
  }
  for (uint32_t c = 0; c < 4; ++c)
    for (uint32_t i = 0; i < kPwlPoints; ++i) tables_[fifo][c][i] = table[c][i];

  if (d0) {
    load_d0(fifo);
    gamma_on_[fifo] = !linear;
    update_d0_enables(fifo);
    return ColorStatus::Ok;
  }
  // GEN5: the enable stays set; the table is loaded word by word with read-back.
  regs_.set_bits32(reg::scaler_dispbkgndx(fifo), reg::kScalerDispbkgndGamma);
  gamma_on_[fifo] = true;
  if (!load_gen5(fifo, hdisplay)) [[unlikely]] {
    retries_left_[fifo] = kVblankRetries;
    return ColorStatus::Retrying;
  }
  retries_left_[fifo] = 0;
  return ColorStatus::Ok;
}

ColorStatus OutputColor::clear_gamma(uint32_t fifo, uint32_t hdisplay) {
  return set_gamma(fifo, ArrayView<const uint16_t>(), ArrayView<const uint16_t>(), ArrayView<const uint16_t>(), hdisplay);
}

ColorStatus OutputColor::retry_gamma(uint32_t fifo, uint32_t hdisplay) {
  if (fifo >= kFifoCount || retries_left_[fifo] == 0) return ColorStatus::Ok;
  if (load_gen5(fifo, hdisplay)) {
    retries_left_[fifo] = 0;
    return ColorStatus::Ok;
  }
  --retries_left_[fifo];
  return retries_left_[fifo] == 0 ? ColorStatus::GaveUp : ColorStatus::Retrying;
}

ColorStatus OutputColor::set_ctm(uint32_t fifo, ArrayView<const uint64_t> m) {
  const Generation generation = hvs_.generation();
  if (generation == Generation::Gen4) return ColorStatus::Unsupported;
  if (fifo >= kFifoCount || m.size() != 9) [[unlikely]] return ColorStatus::BadArgument;
  const bool d0 = hvs_.d0();
  if (generation == Generation::Gen5) {
    for (const uint64_t c : m)
      if ((c & ~kSign) > kOne) [[unlikely]] return ColorStatus::OutOfRange;
    uint32_t v[9];
    for (uint32_t i = 0; i < 9; ++i) v[i] = ctm_twos_complement(m[i], 10, 9);
    regs_.write32(gen5_oledcoef(2, fifo), reg::kScalerOledcoef2RToR.place(v[0]) | reg::kScalerOledcoef2RToG.place(v[3]) | reg::kScalerOledcoef2RToB.place(v[6]));
    regs_.write32(gen5_oledcoef(1, fifo), reg::kScalerOledcoef1GToR.place(v[1]) | reg::kScalerOledcoef1GToG.place(v[4]) | reg::kScalerOledcoef1GToB.place(v[7]));
    regs_.write32(gen5_oledcoef(0, fifo), reg::kScalerOledcoef0BToR.place(v[2]) | reg::kScalerOledcoef0BToG.place(v[5]) | reg::kScalerOledcoef0BToB.place(v[8]));
    regs_.write32(gen5_oledoffs(fifo), kGen5OledoffsEnb);
    ctm_on_[fifo] = true;
    identity_left_[fifo] = false;
    return ColorStatus::Ok;
  }
  if (d0) {
    if (gamma_on_[fifo]) [[unlikely]] return ColorStatus::Conflict;
    for (const uint64_t c : m)
      if ((c & ~kSign) >= 4 * kOne) [[unlikely]] return ColorStatus::OutOfRange;
    const uint32_t base = d0_csc(fifo);
    for (uint32_t row = 0; row < 3; ++row) {
      const uint32_t at = base + 0x10 * row;
      regs_.write32(at, kD0Mat0Ry.place(ctm_twos_complement(m[row * 3], 16, 13)));   // OFFS 0
      regs_.write32(at + 4, kD0Mat1Gu.place(ctm_twos_complement(m[row * 3 + 1], 16, 13)) | kD0Mat1Bv.place(ctm_twos_complement(m[row * 3 + 2], 16, 13)));
      regs_.write32(at + 8, kD0Clamp);
    }
    regs_.write32(base + kD0CscCfg, 0);
    ctm_on_[fifo] = true;
    update_d0_enables(fifo);
    return ColorStatus::Ok;
  }
  // C0: CFC2 with 25-bit S2.22 coefficients, column 3 zero.
  const uint32_t base = cfc2(fifo);
  regs_.write32(base + kCfc2MaLshf, 0);
  for (uint32_t row = 0; row < 3; ++row) {
    for (uint32_t col = 0; col < 4; ++col) {
      const uint32_t value = col < 3 ? ctm_twos_complement(m[row * 3 + col], 25, 22) : 0;
      regs_.write32(base + kCfc2MaCoeff + (row * 4 + col) * 4, value);
    }
  }
  regs_.write32(base + kCfc2NlCscCtrl, kCfc2MaEn);
  regs_.set_bits32(reg::scaler6_dispx_ctrl1(false, fifo), kCtrl1CscEn);
  ctm_on_[fifo] = true;
  return ColorStatus::Ok;
}

ColorStatus OutputColor::clear_ctm(uint32_t fifo) {
  const Generation generation = hvs_.generation();
  if (generation == Generation::Gen4) return ColorStatus::Unsupported;
  if (fifo >= kFifoCount) [[unlikely]] return ColorStatus::BadArgument;
  if (!ctm_on_[fifo]) return ColorStatus::Ok;
  if (generation == Generation::Gen5) {
    if (hvs_.channel_enabled(fifo)) {
      // Clearing ENB on a running channel can stall it: the identity instead, ENB kept until the channel stops.
      const ColorStatus status = set_ctm(fifo, kIdentity);
      identity_left_[fifo] = true;
      ctm_on_[fifo] = false;
      return status;
    }
    regs_.write32(gen5_oledoffs(fifo), 0);
    ctm_on_[fifo] = false;
    return ColorStatus::Ok;
  }
  ctm_on_[fifo] = false;
  if (hvs_.d0()) {
    update_d0_enables(fifo);
    return ColorStatus::Ok;
  }
  regs_.write32(cfc2(fifo) + kCfc2NlCscCtrl, 0);
  regs_.clear_bits32(reg::scaler6_dispx_ctrl1(false, fifo), kCtrl1CscEn);
  return ColorStatus::Ok;
}

void OutputColor::channel_stopped(uint32_t fifo) {
  if (hvs_.generation() != Generation::Gen5 || fifo >= kFifoCount || !identity_left_[fifo]) return;
  regs_.write32(gen5_oledoffs(fifo), 0);
  identity_left_[fifo] = false;
}

}  // namespace hardware::vc4_display
