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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDspp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

namespace dspp_gen = dpu_reg::dspp;
// The generated names read OUTPUT_INPUT: GREEN_R is the R term of the G output (term base + 4 * output).
static_assert(dspp_reg::kPccTermBase[1] == dspp_gen::kPccRedROff && dspp_reg::kPccTermBase[1] + 4 == dspp_gen::kPccGreenROff &&
              dspp_reg::kPccTermBase[1] + 8 == dspp_gen::kPccBlueROff && dspp_reg::kPccTermBase[2] == dspp_gen::kPccRedGOff &&
              dspp_reg::kPccTermBase[2] + 4 == dspp_gen::kPccGreenGOff && dspp_reg::kPccTermBase[3] + 8 == dspp_gen::kPccBlueBOff);
static_assert(dspp_reg::kGcC0Data == dspp_gen::kGcC0Off && dspp_reg::kGcC1Data == dspp_gen::kGcC1Off && dspp_reg::kGcC2Data == dspp_gen::kGcC2Off &&
              dspp_reg::kGcC0Index == dspp_gen::kGcC0IndexOff && dspp_reg::kGcC1Index == dspp_gen::kGcC1IndexOff &&
              dspp_reg::kGcC2Index == dspp_gen::kGcC2IndexOff && dspp_reg::kGcLutSwap == dspp_gen::kGcLutSwapOff &&
              dspp_reg::kGc8BitRound == dspp_gen::kGc8bRoundEn && dspp_reg::kEnable == dspp_gen::kGcEn && dspp_reg::kEnable == dspp_gen::kPccEn);
static_assert(kGammaEntries == dpu_reg::dspp_header::kDpuGammaLutSize && kGcWords == dpu_reg::dspp_header::kPgcTblLen);

namespace {
constexpr uint64_t kSignBit = uint64_t{1} << 63;
constexpr uint32_t kTermsFirstOrder = (1u << static_cast<uint32_t>(PccTerm::R)) | (1u << static_cast<uint32_t>(PccTerm::G)) |
                                      (1u << static_cast<uint32_t>(PccTerm::B));
constexpr uint32_t kTermsSecondOrderV4 = (1u << static_cast<uint32_t>(PccTerm::Rr)) | (1u << static_cast<uint32_t>(PccTerm::Gg)) |
                                         (1u << static_cast<uint32_t>(PccTerm::Bb));
constexpr uint32_t kAllTerms = (1u << kPccTermCount) - 1;

// One 16-bit curve value as a 10-bit entry, rounded to nearest.
constexpr uint32_t gamma_entry(uint16_t value) {
  const uint32_t rounded = (uint32_t{value} + 32u) >> 6;
  return rounded > 0x3ffu ? 0x3ffu : rounded;
}
}  // namespace

uint32_t pcc_coefficient_from_s31_32(uint64_t value) {
  // Magnitude in S31.32 -> 2.15 fixed point: drop 17 fraction bits; anything of 4.0 or more saturates to the largest positive value.
  const uint64_t magnitude = (value & ~kSignBit) >> 17;
  const uint32_t clamped = magnitude > 0x1ffffu ? 0x1ffffu : static_cast<uint32_t>(magnitude);
  const bool negative = (value & kSignBit) != 0 && clamped != 0;
  return (negative ? 0u - clamped : clamped) & dspp_reg::kPccCoefficientMask;
}

PccConfig pcc_from_ctm(const uint64_t (&ctm)[9]) {
  PccConfig config{};
  for (uint32_t out = 0; out < 3; ++out) {
    for (uint32_t in = 0; in < 3; ++in) {
      const uint32_t term = static_cast<uint32_t>(PccTerm::R) + in;
      config.value[term][out] = pcc_coefficient_from_s31_32(ctm[3 * out + in]);
    }
  }
  config.present = static_cast<uint16_t>(kTermsFirstOrder);
  return config;
}

bool gc_pack(ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue, ArrayView<uint32_t> c0,
             ArrayView<uint32_t> c1, ArrayView<uint32_t> c2) {
  const bool sizes = red.size() == kGammaEntries && green.size() == kGammaEntries && blue.size() == kGammaEntries && c0.size() == kGcWords &&
                     c1.size() == kGcWords && c2.size() == kGcWords;
  if (!sizes) [[unlikely]] return false;
  for (uint32_t i = 0; i < kGcWords; ++i) {
    c0[i] = gamma_entry(green[2 * i]) | gamma_entry(green[2 * i + 1]) << 16;
    c1[i] = gamma_entry(blue[2 * i]) | gamma_entry(blue[2 * i + 1]) << 16;
    c2[i] = gamma_entry(red[2 * i]) | gamma_entry(red[2 * i + 1]) << 16;
  }
  return true;
}

BlockError Dspp::set_pcc(const PccConfig& config) {
  if (dspp_.pcc_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  const uint32_t present = config.present & kAllTerms;
  if (present == 0) [[unlikely]] return BlockError::BadArgument;
  if ((present & kTermsSecondOrderV4) != 0 && dspp_.pcc_version < dspp_reg::kPccVersionSecondOrder) [[unlikely]] return BlockError::BadArgument;
  for (uint32_t term = 0; term < kPccTermCount; ++term) {
    if ((present & (1u << term)) == 0) continue;
    const uint32_t mask = term == static_cast<uint32_t>(PccTerm::Constant) ? dspp_reg::kPccConstantMask : dspp_reg::kPccCoefficientMask;
    for (uint32_t out = 0; out < 3; ++out) mdp_.write32(pcc(dspp_reg::kPccTermBase[term] + 4 * out), config.value[term][out] & mask);
  }
  mdp_.write32(pcc(dspp_reg::kPccEnable), dspp_reg::kEnable);
  return BlockError::None;
}

BlockError Dspp::disable_pcc() {
  if (dspp_.pcc_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  mdp_.write32(pcc(dspp_reg::kPccEnable), 0);
  return BlockError::None;
}

BlockError Dspp::set_gc(const GcTables& tables) {
  if (dspp_.gc_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  if (tables.c0.size() != kGcWords || tables.c1.size() != kGcWords || tables.c2.size() != kGcWords) [[unlikely]] return BlockError::BadArgument;
  mdp_.write32(gc(dspp_reg::kGcC0Index), 0);
  mdp_.write32(gc(dspp_reg::kGcC1Index), 0);
  mdp_.write32(gc(dspp_reg::kGcC2Index), 0);
  for (uint32_t i = 0; i < kGcWords; ++i) {
    mdp_.write32(gc(dspp_reg::kGcC0Data), tables.c0[i]);
    mdp_.write32(gc(dspp_reg::kGcC1Data), tables.c1[i]);
    mdp_.write32(gc(dspp_reg::kGcC2Data), tables.c2[i]);
  }
  mdp_.write32(gc(dspp_reg::kGcLutSwap), 1);
  mdp_.write32(gc(dspp_reg::kGcEnable), dspp_reg::kEnable | (tables.round_8bit ? dspp_reg::kGc8BitRound : 0u));
  return BlockError::None;
}

BlockError Dspp::disable_gc() {
  if (dspp_.gc_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  mdp_.write32(gc(dspp_reg::kGcEnable), 0);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
