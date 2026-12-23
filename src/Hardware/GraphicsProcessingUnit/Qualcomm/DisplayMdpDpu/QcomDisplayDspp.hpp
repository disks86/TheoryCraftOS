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

// The destination surface processor (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.15): polynomial colour correction (PCC) and the gamma
// LUT (GC) of the DSPP behind a mixer. Flushing is the CTL's (Ctl::flush_dspp: DPU >= 7 per sub-block, earlier one bit per DSPP).
//
// PCC layout (downstream, 5.15): each term has three registers, `term base + 4 * output` (output 0 = R/Y, 1 = G/Cb, 2 = B/Cr): constant
// 0x004, R 0x010, G 0x01c, B 0x028, RG 0x034, RB 0x040, GB 0x04c, RGB 0x058, and on PCC v4 and later RR 0x064, GG 0x070, BB 0x07c.
// Coefficients are 18-bit fields (S2.15, two's complement presumed: see the status file), the constant a 16-bit field; bit 0 of the
// sub-block's first register enables the block.
//
// GC layout: three index registers set to 0 (C0 at +0x08, C1 +0x10, C2 +0x18), then 512 words per component written to the data
// registers (C0 +0x04, C1 +0x0c, C2 +0x14) in turn; each word packs two 10-bit entries (even entry [9:0], odd entry [25:16]) of a
// 1024-entry curve; C0 is green, C1 blue, C2 red. Then the LUT swap (+0x1c = 1) and the enable register (+0x00: bit 0 enable, bit 1
// 8-bit rounding).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

namespace dspp_reg {
inline constexpr uint32_t kPccEnable = 0x000;
inline constexpr uint32_t kPccTermBase[11] = {0x004, 0x010, 0x01c, 0x028, 0x034, 0x040, 0x04c, 0x058, 0x064, 0x070, 0x07c};
inline constexpr uint32_t kPccCoefficientMask = 0x3ffff, kPccConstantMask = 0xffff;
inline constexpr uint32_t kGcEnable = 0x00, kGcC0Data = 0x04, kGcC0Index = 0x08, kGcC1Data = 0x0c, kGcC1Index = 0x10, kGcC2Data = 0x14,
                          kGcC2Index = 0x18, kGcLutSwap = 0x1c;
inline constexpr uint32_t kEnable = 1u << 0, kGc8BitRound = 1u << 1;
inline constexpr uint32_t kPccVersionSecondOrder = 0x40000;   // PCC v4: the RR, GG and BB terms
}  // namespace dspp_reg

enum class PccTerm : uint8_t { Constant, R, G, B, Rg, Rb, Gb, Rgb, Rr, Gg, Bb };
inline constexpr uint32_t kPccTermCount = 11;

// The values of the terms to write: `value[term][output]` as register fields; `present` has bit `term` for each term written (the
// others keep their contents).
struct PccConfig {
  uint32_t value[kPccTermCount][3];
  uint16_t present;
};

// A DRM colour transformation matrix (S31.32 sign-magnitude, row-major, `out = M * in`) as a PCC with the nine linear terms. Each
// value becomes S2.15 two's complement in 18 bits; magnitudes of 4 or more saturate.
PccConfig pcc_from_ctm(const uint64_t (&ctm)[9]);
// One S31.32 sign-magnitude value as the 18-bit field.
uint32_t pcc_coefficient_from_s31_32(uint64_t value);

inline constexpr uint32_t kGammaEntries = 1024, kGcWords = 512;
// A 1024-entry curve (16-bit values per component, as DRM gives them) packed into the three 512-word GC tables (C0 green, C1 blue,
// C2 red). False when a view has the wrong size.
[[nodiscard]] bool gc_pack(ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue, ArrayView<uint32_t> c0,
                           ArrayView<uint32_t> c1, ArrayView<uint32_t> c2);

struct GcTables {
  ArrayView<const uint32_t> c0, c1, c2;   // 512 words each
  bool round_8bit;
};

class Dspp {
 public:
  Dspp(driver::IRegisterSpace& mdp, const DsppConfig& dspp) : mdp_(mdp), dspp_(dspp) {}

  uint8_t id() const { return dspp_.id; }

  // The terms of `config` in term order (three outputs each), then the enable. NoSuchBlock without a PCC; BadArgument for a
  // second-order term on PCC before v4 or for no term at all.
  [[nodiscard]] BlockError set_pcc(const PccConfig& config);
  [[nodiscard]] BlockError disable_pcc();
  // The GC tables, the swap and the enable. NoSuchBlock without a GC; BadArgument when a table is not 512 words.
  [[nodiscard]] BlockError set_gc(const GcTables& tables);
  [[nodiscard]] BlockError disable_gc();

 private:
  uint32_t pcc(uint32_t offset) const { return dspp_.base + dspp_.pcc_base + offset; }
  uint32_t gc(uint32_t offset) const { return dspp_.base + dspp_.gc_base + offset; }

  driver::IRegisterSpace& mdp_;
  const DsppConfig& dspp_;
};

}  // namespace hardware::qcom_display
