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

// PINGPONG, MERGE_3D and CWB (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.10, 5.11): the dither after the mixer, the tear check of
// DPU < 5, the DSC path of DPU < 7 (DSC_MODE and the DCE output swap), the 3D merge that joins two mixers, and the concurrent
// writeback mux. One object per block in use; the owning display path serializes its calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTearCheck.hpp"

namespace hardware::qcom_display {

namespace pp_reg {
inline constexpr uint32_t kDscMode = 0x0a0, kDceDataOutSwap = 0x0c8;
inline constexpr uint32_t kDceSwapEndian = 1u << 18;
inline constexpr uint32_t kDitherEn = 0x0, kDitherBitdepth = 0x4, kDitherMatrix = 0x8;
inline constexpr uint32_t kDitherTemporal = 1u << 8;
inline constexpr uint32_t kDitherMatrixEntries = 16;
}  // namespace pp_reg

namespace merge_3d_reg {
inline constexpr uint32_t kMux = 0x0, kMode = 0x4;
}
namespace cwb_reg {
inline constexpr uint32_t kMux = 0x0, kMode = 0x4, kMuxNone = 0xf;
}

// 5.10: the default 4x4 dither matrix.
inline constexpr uint8_t kDefaultDitherMatrix[pp_reg::kDitherMatrixEntries] = {15, 7, 13, 5, 3, 11, 1, 9, 12, 4, 14, 6, 0, 8, 2, 10};

struct DitherConfig {
  uint8_t bitdepth[4];   // target bits per component 0..3 (0..8)
  bool temporal;
  uint8_t matrix[pp_reg::kDitherMatrixEntries];
};
// The dither of a 6-bit panel (5.10): all components to 6 bits, spatial only, the default matrix.
DitherConfig dither_for_6bpc_panel();
// BITDEPTH: per component code 0 (<= 6 bits), 1 (7), 2 (8) in 2-bit fields, temporal bit 8. BadArgument for a depth above 8.
[[nodiscard]] BlockError encode_dither_bitdepth(const DitherConfig& config, uint32_t* out);

class Pingpong {
 public:
  Pingpong(driver::IRegisterSpace& mdp, const Catalog& catalog, const PingpongConfig& pp)
      : mdp_(mdp), catalog_(catalog), pp_(pp), tear_(mdp, pp.base) {}

  uint8_t id() const { return pp_.id; }
  IrqIndex done_irq() const { return pp_.irq_done; }
  IrqIndex read_pointer_irq() const { return pp_.irq_rdptr; }

  // BITDEPTH, the four MATRIX words (four 4-bit entries each), then DITHER_EN = 1. NoSuchBlock without a dither sub-block.
  [[nodiscard]] BlockError set_dither(const DitherConfig& config);
  // DITHER_EN = 0 alone.
  [[nodiscard]] BlockError disable_dither();

  // DPU < 5: the tear check lives here.
  [[nodiscard]] BlockError tear_check(TearCheck** out);

  // DPU < 7: DSC_MODE = 1 and DCE_DATA_OUT_SWAP bit 18 set; disable writes DSC_MODE = 0 and clears the swap bit.
  [[nodiscard]] BlockError enable_dsc();
  [[nodiscard]] BlockError disable_dsc();

 private:
  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const PingpongConfig& pp_;
  TearCheck tear_;
};

// MERGE_3D blend modes (5.11).
enum class Merge3dMode : uint8_t { Off = 0, FrameInterleave = 1, HorizontalRowInterleave = 2, VerticalRowInterleave = 3, ColumnInterleave = 4 };
constexpr uint32_t encode_merge_3d_mode(Merge3dMode mode) {
  return mode == Merge3dMode::Off ? 0u : (1u | (static_cast<uint32_t>(mode) - 1) << 1);
}

class Merge3d {
 public:
  Merge3d(driver::IRegisterSpace& mdp, const Merge3dConfig& block) : mdp_(mdp), block_(block) {}
  uint8_t id() const { return block_.id; }
  // MUX = 0, then MODE (Linux joins two mixers with horizontal row interleave).
  [[nodiscard]] BlockError set_mode(Merge3dMode mode);

 private:
  driver::IRegisterSpace& mdp_;
  const Merge3dConfig& block_;
};

// Where the CWB taps the real-time display.
enum class CwbTap : uint8_t { MixerOut = 0, DsppOut = 1 };

class Cwb {
 public:
  Cwb(driver::IRegisterSpace& mdp, const Catalog& catalog, const CwbConfig& block) : mdp_(mdp), catalog_(catalog), block_(block) {}
  uint8_t id() const { return block_.id; }
  // MUX = the real-time PINGPONG index (kNoBlock: 0xf, the CWB is unused), MODE = the tap point.
  [[nodiscard]] BlockError configure(uint8_t pingpong, CwbTap tap);

 private:
  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const CwbConfig& block_;
};

}  // namespace hardware::qcom_display
