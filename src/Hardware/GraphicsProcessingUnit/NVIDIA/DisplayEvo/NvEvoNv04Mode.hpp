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

// NV04-style mode setting (docs/Hardware/Nvidia/DisplayEvo.md 7.1, 12.1): the VGA timing values and their register encoding (12.1.2),
// the extended state and scanout base (12.1.3), the FIFO arbitration for NV04, NV10 to NV1x and NV20+ (12.1.5) with its inputs from
// the memory configuration (or, on nForce and nForce2, from PCI configuration words the family unit reads), DPMS (12.1.6), the hardware
// cursor address, enable and position with the NV40 fix-up (12.1.7), and the display's init and fini (7.1): unlock, the NV11 VPLL
// check, the saved state of every head and its restore, and the prepare / commit steps of 12.1.1.
//
// The flat-panel timing generator and TV encoder values of a digital or TV output come from the encoder code (NV30NV40.md "Digital
// outputs", "TV encoder"): the request carries them in its base state, and this code keeps them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04State.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_evo {

enum class NvEvoNv04Output : uint8_t { Analog, Tmds, Lvds, Tv };

struct NvEvoNv04Mode {
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool interlaced = false;
  bool double_scan = false;
  bool half_clock = false;        // SR01 0x29: the dot clock halved
  bool polarity_given = false;    // false: the misc output polarity comes from the vertical size (12.1.2)
  bool hsync_negative = false;
  bool vsync_negative = false;
};

// The 12.1.2 values in character clocks and lines.
struct NvEvoNv04Timing {
  uint32_t horiz_display = 0, horiz_start = 0, horiz_end = 0, horiz_total = 0, horiz_blank_start = 0, horiz_blank_end = 0;
  uint32_t vert_display = 0, vert_start = 0, vert_end = 0, vert_total = 0, vert_blank_start = 0, vert_blank_end = 0;
};

// The 12.1.2 values, with the flat-panel override and the odd interlaced vertTotal. BadArgument for a mode the registers cannot hold
// (hdisplay below 8, sync or total out of order, horizTotal above 9 bits, vertTotal above 12 bits).
[[nodiscard]] NvEvoStatus nv_evo_nv04_timing(const NvEvoNv04Mode& mode, bool flat_panel, NvEvoNv04Timing& out);
// Encodes the misc output, sequencer, CRTC (CR00 to CR18, CR19 pitch, CR1A, CR25, CR2D, CR39, CR41, CR42), graphics and attribute
// registers of 12.1.2 into `state`. `pitch` in bytes, a multiple of 8 below 32 KiB, else BadArgument.
[[nodiscard]] NvEvoStatus nv_evo_nv04_encode_timing(const NvEvoNv04Mode& mode, const NvEvoNv04Timing& t, uint32_t pitch, NvEvoNv04HeadState& state);
// Writes the pitch to CR13, CR19 bits 7:5 and CR42 bit 6 (12.1.2, 12.1.3).
[[nodiscard]] NvEvoStatus nv_evo_nv04_encode_pitch(uint32_t pitch, NvEvoNv04HeadState& state);

// FIFO arbitration (12.1.5).
struct NvEvoNv04ArbInput {
  uint32_t pclk_khz = 0, mclk_khz = 0, nvclk_khz = 0;
  uint32_t bpp = 0;             // bits per pixel of the scanout (8, 16, 32)
  bool two_heads = false;
  uint32_t mem_type = 0;        // PFB CFG0 bit 0
  uint32_t mem_width = 64;      // 64 or 128
  uint32_t cas = 0;             // CAS latency
  uint32_t page_miss = 0;       // page-miss cost
};
struct NvEvoNv04Arb {
  uint32_t burst = 0;     // bytes (NV04, NV10); the code value written for NV20+ and C51
  uint32_t lwm = 0;       // bytes (NV04, NV10)
  uint8_t cr1b = 0, cr20 = 0, cr47 = 0;
};
// The PCI configuration words nForce (0x01a0) and nForce2 (0x01f0) take their memory facts from (12.1.5): device 0:0.3 register 0x6c,
// 0:0.5 register 0x4c and 0:0.1 register 0x7c, read by the family unit.
struct NvEvoNforceMemory {
  uint32_t pci_0_3_6c = 0;
  uint32_t pci_0_5_4c = 0;
  uint32_t pci_0_1_7c = 0;
};
// Computes the arbitration for the chip (NV04, NV10 to NV1x, NV20+, C51/C512). BadArgument when a clock is 0, bpp is not 8, 16 or 32,
// or the memory cannot feed the scanout (NV10: fill rate not above drain rate, or no burst fits).
[[nodiscard]] NvEvoStatus nv_evo_nv04_arbitrate(const NvEvoNv04Config& config, const NvEvoNv04ArbInput& in, NvEvoNv04Arb& out);
// Fills the memory and clock inputs (mclk and nvclk from the MPLL and NVPLL, type, width, CAS, page miss) from the registers, or on
// nForce / nForce2 from `nforce` (BadArgument when those chips get none). pclk, bpp and two_heads are the caller's.
[[nodiscard]] NvEvoStatus nv_evo_nv04_arb_inputs(NvEvoNv04Vga& vga, const Optional<NvEvoNforceMemory>& nforce, NvEvoNv04ArbInput& in);

// What a mode set needs (12.1.1 step 2).
struct NvEvoNv04ModeRequest {
  uint32_t head = 0;
  NvEvoNv04Mode mode;
  NvEvoNv04Output output = NvEvoNv04Output::Analog;
  bool off_chip = false;        // the digital output's transmitter is outside the chip (CR59, CR9F)
  uint32_t fb_offset = 0;       // scanout surface in VRAM
  uint32_t pitch = 0;           // bytes
  uint32_t depth = 24;          // 8, 15, 16 or 24 (24 = 32 bpp)
  uint32_t x = 0, y = 0;        // panning
  NvEvoNv04Arb arb;             // from nv_evo_nv04_arbitrate()
};
constexpr uint32_t nv_evo_nv04_bytes_per_pixel(uint32_t depth) { return depth == 8 ? 1u : depth == 24 ? 4u : 2u; }
// The new state of the head from `base` (normally the head's saved state, with the encoder's flat-panel and TV registers): VGA timing,
// extended state, FIFO, PLL_COEFF_SELECT (from `pll_select_now`, the register as it stands) and the VPLL clock. `head0_saved` is head 0's
// saved state (CR4B, CR52 come from it). BadArgument for a bad mode, depth, pitch or head.
[[nodiscard]] NvEvoStatus nv_evo_nv04_compute(const NvEvoNv04Config& config, const NvEvoNv04ModeRequest& request, const NvEvoNv04HeadState& base,
                                              const NvEvoNv04HeadState& head0_saved, uint32_t pll_select_now, NvEvoNv04HeadState& out);
// The scanout start of 12.1.3: (offset & ~3) + y * pitch + x * bytes per pixel. BadArgument when it does not fit 32 bits.
[[nodiscard]] NvEvoStatus nv_evo_nv04_start_address(uint32_t offset, uint32_t pitch, uint32_t x, uint32_t y, uint32_t depth, uint32_t& out);

enum class NvEvoDpms : uint8_t { On, Standby, Suspend, Off };

class NvEvoNv04Display {
 public:
  static constexpr uint64_t kDpmsSettleUs = 10000;   // 12.1.6

  // `vram_bytes`: for the overlay limits of a state load.
  NvEvoNv04Display(NvEvoNv04Vga& vga, INvEvoBios& bios, uint64_t vram_bytes);

  // 7.1 steps 2 to 4: unlock both heads (the lock state and CR21 saved), the NV11 VPLL check, and the saved state of every head. A
  // failure relocks what was unlocked. Step 5 (the VGA font) is not done: see the status file. Step 7 is nv_evo_set_vblank().
  [[nodiscard]] NvEvoStatus init();
  // Hands the display back: every head's saved state loaded, CR21 and the lock state restored. The first failure is returned; every
  // head is still restored.
  [[nodiscard]] NvEvoStatus fini();
  bool initialized() const { return initialized_; }
  const NvEvoNv04HeadState& saved(uint32_t head) const { return saved_[head & 1u]; }

  // 12.1.1 step 1: head selected, vblank off, DPMS off (screen blanked), CONFIG = 1, NV40 RAMDAC 0x680900 bit 16 cleared.
  [[nodiscard]] NvEvoStatus prepare(uint32_t head);
  // 12.1.1 step 3: the state loaded (6.2), CR46 bit 7 on a big-endian host, DPMS on, vblank on.
  [[nodiscard]] NvEvoStatus commit(uint32_t head, const NvEvoNv04HeadState& state);
  // Computes and commits a mode in one call (prepare, compute from the saved state, commit). `current` gets the loaded state.
  [[nodiscard]] NvEvoStatus set_mode(const NvEvoNv04ModeRequest& request, NvEvoNv04HeadState& current);
  // Pans or flips: START and, when the pitch or FIFO changed, CR13/CR19/CR42 and CR1B/CR20/CR47 (12.1.3).
  [[nodiscard]] NvEvoStatus set_scanout(uint32_t head, uint32_t offset, uint32_t pitch, uint32_t depth, uint32_t x, uint32_t y, const NvEvoNv04Arb& arb);

  // 12.1.6.
  [[nodiscard]] NvEvoStatus set_dpms(uint32_t head, NvEvoDpms state);

  // 12.1.7: the cursor image offset in VRAM (2 KiB aligned, else BadArgument) into CR30/CR31/CR2F, CR31 bit 0 enable and bit 1 double
  // scan; on the NV40 family CU_START_POS is rewritten after each change. CURSOR_CONFIG is part of the mode state (12.1.3).
  [[nodiscard]] NvEvoStatus set_cursor(uint32_t head, uint32_t offset, bool visible, bool double_scan);
  [[nodiscard]] NvEvoStatus show_cursor(uint32_t head, bool visible);
  [[nodiscard]] NvEvoStatus move_cursor(uint32_t head, int32_t x, int32_t y);

 private:
  void cursor_fixup(uint32_t head);
  void relock();

  NvEvoNv04Vga& vga_;
  INvEvoBios& bios_;
  NvEvoNv04StateIo io_;
  NvEvoNv04HeadState saved_[2];
  uint8_t saved_lock_[2] = {};
  uint8_t saved_cr21_[2] = {};
  uint8_t saved_owner_ = 0;
  bool initialized_ = false;
};

}  // namespace hardware::nv_evo
