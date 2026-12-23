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

// The Valleyview/Cherryview DSI clocks (docs/Hardware/Intel/DisplayLegacy.md section 12.22, "Pixel clock and burst ratio" and "DSI PLL
// divider computation"): the pixel clock of a DSI link from the panel mode (dual link, pixel overlap, burst ratio), the DSI PLL
// divider search with its 9-bit LFSR M code, the CCK register values, the PLL enable/disable over the CCK sideband unit, and the
// readback of a running PLL (for the takeover of a firmware-lit panel).
//
// The pure functions never write. DsiPll::enable/disable take the IOSF lock per access (Sideband); they wait, so never from an
// interrupt handler.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// The DSI pixel formats as the VBT (block 52 `videomode_color_format`) and MIPI_DSI_FUNC_PRG bits 10:7 number them.
enum class DsiPixelFormat : uint8_t { Rgb565 = 1, Rgb666Packed = 2, Rgb666 = 3, Rgb888 = 4 };
// Video transfer modes (VBT `video_transfer_mode`, MIPI_VIDEO_MODE_FORMAT bits 1:0).
enum class DsiVideoMode : uint8_t { NonBurstSyncPulse = 1, NonBurstSyncEvents = 2, Burst = 3 };
// VBT `dual_link`.
enum class DsiDualLink : uint8_t { None = 0, FrontBack = 1, PixelAlternate = 2 };

// Bits per pixel on the link: 24 RGB888, 18 packed RGB666, 24 loosely packed RGB666, 16 RGB565; 0 for a value the VBT may not hold.
[[nodiscard]] constexpr uint32_t dsi_bits_per_pixel(DsiPixelFormat format) {
  switch (format) {
    case DsiPixelFormat::Rgb565: return 16;
    case DsiPixelFormat::Rgb666Packed: return 18;
    case DsiPixelFormat::Rgb666: return 24;
    case DsiPixelFormat::Rgb888: return 24;
  }
  return 0;
}

// What the clock computation needs of a DSI link.
struct DsiLinkClockInput {
  DisplayMode mode;                      // the VBT panel mode (its clock in kHz)
  DsiPixelFormat format = DsiPixelFormat::Rgb888;
  uint8_t lanes = 4;                     // 1 to 4
  bool command_mode = false;
  DsiVideoMode video_mode = DsiVideoMode::NonBurstSyncPulse;
  DsiDualLink dual_link = DsiDualLink::None;
  uint8_t pixel_overlap = 0;             // front/back dual link
  uint32_t target_burst_khz = 0;         // VBT target burst frequency (burst video mode)
};

enum class DsiClockCheck : uint8_t { Ok, BadFormat, BadLanes, ClockZero, BurstBelowBitRate, DsiClockOutOfRange, NoDividers, WrongPlatform };

struct DsiLinkClock {
  uint32_t pclk_khz = 0;                 // per link, after the burst ratio: what the PLL is searched for
  uint32_t burst_ratio = 100;            // in percent (100 outside burst mode)
  uint32_t bit_rate_khz = 0;             // per lane at pclk_khz (the D-PHY's UI rate)
};

// "Pixel clock and burst ratio". Empty (and `why` set) for a format, lane count or burst target the document refuses.
[[nodiscard]] Optional<DsiLinkClock> dsi_link_clock(const DsiLinkClockInput& input, DsiClockCheck* why = nullptr);

// The 9-bit LFSR code of the M divider, M 62 to 100 (the table of step 5); 0 for an M outside the table.
[[nodiscard]] uint16_t dsi_pll_lfsr(uint32_t m);
// The M whose code is `code`, 0 when no M in the table has it.
[[nodiscard]] uint32_t dsi_pll_m_from_lfsr(uint16_t code);

struct DsiPllDividers {
  uint32_t m = 0, p = 0, n = 0, reference_khz = 0;
  uint32_t dsi_clock_khz = 0;            // M * ref / (P * N), integer division
};

struct DsiPllPlan {
  DsiPllDividers dividers;
  uint32_t control = 0;                  // CCK_REG_DSI_PLL_CONTROL with DSI_PLL_VCO_EN
  uint32_t divider = 0;                  // CCK_REG_DSI_PLL_DIVIDER
  uint32_t port_clock_khz = 0;           // the pixel clock the PLL gives a link (step 6)
  uint32_t pipe_clock_khz = 0;           // doubled for dual link
};

// Bits of the `ports` arguments: port A and port C.
inline constexpr uint8_t kDsiPortA = 1u << 0;
inline constexpr uint8_t kDsiPortC = 1u << 1;

// Steps 1 to 6 for a link clock: the divider search on `platform` (Valleyview or Cherryview), the register values for `ports`.
[[nodiscard]] Optional<DsiPllPlan> plan_dsi_pll(Platform platform, uint32_t pclk_khz, DsiPixelFormat format, uint8_t lanes, uint8_t ports,
                                                bool dual_link, DsiClockCheck* why = nullptr);
// The dividers of a running PLL from its two register values (the inverse of step 4 and 5); empty when the P field is not one-hot,
// N is not a power of two the hardware has, or the M code is not in the table.
[[nodiscard]] Optional<DsiPllDividers> decode_dsi_pll(Platform platform, uint32_t control, uint32_t divider);
// Step 6: the pixel clock a DSI clock gives `lanes` lanes of `format`.
[[nodiscard]] uint32_t dsi_pixel_clock_from_dsi_clock(uint32_t dsi_clock_khz, DsiPixelFormat format, uint8_t lanes);

class DsiPll {
 public:
  explicit DsiPll(const DisplayIo& io) : io_(io) {}

  // "DSI PLL enable": control 0, the divider, the control without the VCO enable, at least 0.5 us, the control with it, then the lock
  // bit polled every 500 us for up to 20 ms. NoSideband, SidebandFailed, Timeout (the PLL is left as written), WrongPlatform.
  [[nodiscard]] DisplayStatus enable(const DsiPllPlan& plan) const;
  // "Disable": the VCO enable cleared and the LDO gate set, in one read-modify-write.
  [[nodiscard]] DisplayStatus disable() const;
  // The two CCK registers (for decode_dsi_pll).
  [[nodiscard]] DisplayStatus read(uint32_t* control, uint32_t* divider) const;

  static constexpr uint64_t kLockPollUs = 500;
  static constexpr uint64_t kLockTimeoutUs = 20000;
  static constexpr uint64_t kVcoSettleUs = 10;   // the document's 0.5 us minimum; the reference sleeps 10 to 50 us

 private:
  [[nodiscard]] DisplayStatus check() const;
  DisplayIo io_;
};

}  // namespace hardware::intel_display_legacy
