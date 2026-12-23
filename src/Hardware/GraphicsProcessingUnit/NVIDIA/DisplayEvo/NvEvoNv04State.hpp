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

// The full register state of one NV04-style head and its save and load (docs/Hardware/Nvidia/DisplayEvo.md 6.2, 7.1 step 4, 15): the
// RAMDAC registers, the pixel PLL, the PCRTC extended registers, the extended CRTC registers with the CR58 file, the palette and the
// standard VGA registers, loaded in the order of 6.2 under VGA protect, with the CR53/CR54 retrace wait on GeForce4-class chips before
// Kelvin, the video overlay stopped, and the NV40 cursor fix-up. Which registers exist follows the chip (NV10+, NV11 / NV17 class,
// GeForce4-class, NV20+, NV30+, two-register PLLs, NV40).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

struct NvEvoNv04HeadState {
  static constexpr uint32_t kCrCount = 0xa0;   // CR00 to CR9F
  static constexpr uint32_t kTvRegs = 7, kFpRegs = 7, kDitherTables = 6, kFpDebug = 3;

  // Standard VGA (6.2 step 4).
  uint8_t misc = 0;
  uint8_t sr[5] = {};
  uint8_t gr[9] = {};
  uint8_t ar[0x15] = {};
  // CRTC registers: CR00 to CR18 standard, the extensions of 5.2 at their index; CR58 sub-registers.
  uint8_t cr[kCrCount] = {};
  uint8_t cr58[16] = {};
  uint8_t palette[NvEvoNv04Vga::kPaletteBytes] = {};

  // PCRTC (5.1).
  uint32_t engine_ctrl = 0, cursor_config = 0, r830 = 0, r834 = 0, gpio_ext = 0, r850 = 0, config = 0, start = 0;
  // PRAMDAC of the head (5.3).
  uint32_t cursync = 0, dither_nv11 = 0, general_control = 0, r630 = 0, r634 = 0, tv_setup = 0;
  uint32_t tv[kTvRegs] = {};             // 0x680720 to 0x680738
  uint32_t fp_vert[kFpRegs] = {};        // 0x680800 to 0x680818
  uint32_t fp_horiz[kFpRegs] = {};       // 0x680820 to 0x680838
  uint32_t fp_dither = 0, fp_tg_control = 0, fp_margin_color = 0;
  uint32_t fp_dither_tables[kDitherTables] = {};   // 0x680850 to 0x680864
  uint32_t fp_debug[kFpDebug] = {};      // FP_DEBUG_0 to FP_DEBUG_2
  uint32_t r8c0 = 0, r900 = 0, a20 = 0, a24 = 0, a34 = 0;
  // Head 0's RAMDAC block: PLL_COEFF_SELECT and SEL_CLK, and this head's pixel PLL.
  uint32_t pll_select = 0, sel_clk = 0;
  NvEvoNv04PllRegisters vpll;
  // Nonzero: the load programs this clock through INvEvoBios::set_vpll (a computed mode). 0: the load writes `vpll` back as saved.
  uint32_t vpll_khz = 0;
};

class NvEvoNv04StateIo {
 public:
  // `vram_bytes`: the overlay limits written when the load stops the video overlay (6.2 step 2).
  NvEvoNv04StateIo(NvEvoNv04Vga& vga, uint64_t vram_bytes) : vga_(vga), vram_bytes_(vram_bytes) {}

  // Reads the whole state of `head` (RAMDAC, VGA, palette, extended: the save direction of 7.1 step 4). The extended registers must be
  // unlocked. BadArgument for a head the chip does not have; DeviceLost when the PCRTC reads all-ones.
  [[nodiscard]] NvEvoStatus save(uint32_t head, NvEvoNv04HeadState& out);
  // Loads `state` into `head` in the order of 6.2 under VGA protect (the head selected first). `bios` programs the VPLL when
  // state.vpll_khz is set. A failing VPLL or retrace wait still releases the protect; the CR53/CR54/CR58 writes are skipped when the
  // retrace did not come (writing them outside retrace locks NV17/NV18). The status of the first failure is returned.
  [[nodiscard]] NvEvoStatus load(uint32_t head, const NvEvoNv04HeadState& state, INvEvoBios& bios);

 private:
  void save_ramdac(uint32_t head, NvEvoNv04HeadState& s);
  [[nodiscard]] NvEvoStatus load_ramdac(uint32_t head, const NvEvoNv04HeadState& s, INvEvoBios& bios);
  [[nodiscard]] NvEvoStatus load_extended(uint32_t head, const NvEvoNv04HeadState& s);
  void stop_overlay();
  void load_vga(uint32_t head, const NvEvoNv04HeadState& s);

  NvEvoNv04Vga& vga_;
  uint64_t vram_bytes_;
};

}  // namespace hardware::nv_evo
