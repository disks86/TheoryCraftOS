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

// The clocks of the video engines (docs/Hardware/AMD/SouthernSeaIslands.md 13.2 and 13.3):
//   - GFX6: the UVD clocks VCLK and DCLK from the UPLL (CG_UPLL_FUNC_CNTL*, direct registers) and the VCE clocks EVCLK and ECCLK from the
//     VCEPLL (CG_VCEPLL_FUNC_CNTL*, SMC space), with the divider search, the control-request handshake and the bypass rules of 13.2;
//   - GFX7: VCLK, DCLK and ECLK divided from the system PLL, the post divider from the video BIOS's clock-divider table (default GPU clock
//     input), written to CG_VCLK_CNTL / CG_DCLK_CNTL / CG_ECLK_CNTL with the status polls of 13.3.
// Frequencies are in 10 kHz units throughout. Every register change is a read-modify-write of the named field. All waits go through the
// register access's ITimeSource; no lock of the register access is held across a wait.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_atom {
class AmdAtomInterpreter;
class AmdAtomImage;
}  // namespace hardware::amd_atom

namespace hardware::amd_si {

// 13.2: the divider-search constants of these chips.
inline constexpr uint32_t kUpllVcoMin = 125000;
inline constexpr uint32_t kUpllVcoMax = 250000;
inline constexpr uint32_t kUpllVcoStep = 100;
inline constexpr uint64_t kUpllFbFactor = 16384;
inline constexpr uint32_t kUpllFbMask = 0x03FFFFFF;
inline constexpr uint32_t kUpllPostDivMin = 0;
inline constexpr uint32_t kUpllPostDivMax = 128;
inline constexpr uint32_t kUpllPostDivEvenAbove = 5;
inline constexpr uint32_t kUpllSpareFbDivThreshold = 307200;   // UPLL_SPARE_ISPARE9 set at or above this feedback divider

// 13.2 sequence timings.
inline constexpr uint64_t kPllResetSettleUs = 1000;       // after clearing reset (step 5)
inline constexpr uint64_t kPllRequestSettleUs = 10000;    // between clearing and setting the control request
inline constexpr uint32_t kPllAckPolls = 100;             // acknowledge polls, 10 ms apart
inline constexpr uint64_t kPllAckPollUs = 10000;
inline constexpr uint64_t kPllDividerSettleUs = 15000;    // step 12, both waits
inline constexpr uint64_t kPllOutputSettleUs = 100000;    // after selecting the PLL outputs
// 13.3 status polls.
inline constexpr uint32_t kClockStatusPolls = 100;
inline constexpr uint64_t kClockStatusPollUs = 10000;

// The clock-source selections of CG_UPLL_FUNC_CNTL_2 / CG_VCEPLL_FUNC_CNTL_2.
inline constexpr uint32_t kUpllSourceBypass = 1;
inline constexpr uint32_t kUpllSourcePll = 2;
inline constexpr uint32_t kVcepllSourceBypass = 1;
inline constexpr uint32_t kVcepllSourcePll = 16;

enum class VideoClockStatus : uint8_t {
  Done,              // the clocks run from the PLL (GFX6) or the dividers are written and the status bits came up (GFX7)
  Bypassed,          // GFX6, a wanted clock of 0: the PLL is left in bypass (and, for the VCEPLL, asleep); a success
  NoEngine,          // the chip has no UVD (Hainan) or no VCE (Oland, Hainan, the GFX6 chips of VCE 0.0): nothing was touched
  BadReference,      // GFX6: the reference clock is 0 (nothing was touched)
  NoDividers,        // GFX6: the divider search found no candidate; the PLL is left in bypass
  HandshakeTimeout,  // GFX6: the control request was not acknowledged within 100 polls; the request bit is cleared again
  NoClockDividers,   // GFX7: the video BIOS gave no divider (no interpreter, no table, or the table failed); nothing was written
  StatusTimeout,     // GFX7: the clock's status bit did not come up within 100 polls
};
const char* video_clock_status_name(VideoClockStatus status);
inline bool video_clock_ok(VideoClockStatus status) { return status == VideoClockStatus::Done || status == VideoClockStatus::Bypassed; }

// 13.2 divider search result.
struct UpllDividers {
  uint32_t fb_div = 0;      // already masked with kUpllFbMask
  uint32_t first_div = 0;   // vclk (UPLL) / evclk (VCEPLL) post divider
  uint32_t second_div = 0;  // dclk / ecclk post divider
  uint32_t score = 0;       // the sum of the two shortfalls (10 kHz)
};
// The post divider of one clock for a vco frequency (13.2 step 3). `target` must be non-zero.
uint32_t upll_post_divider(uint32_t vco, uint32_t target);
// The search of 13.2 steps 1-5. Empty when `reference` or either target is 0 or no candidate exists.
[[nodiscard]] Optional<UpllDividers> search_upll_dividers(uint32_t first_10khz, uint32_t second_10khz, uint32_t reference_10khz);

// 13.3: the source of the GFX7 post dividers (the video BIOS's ComputeMemoryEnginePLL with the default GPU clock input).
class IAmdSiClockDividers {
 public:
  virtual ~IAmdSiClockDividers() = default;
  // The post divider for `clock_10khz`; false when none can be had.
  [[nodiscard]] virtual bool post_divider(uint32_t clock_10khz, uint32_t* divider) = 0;
};

// The video BIOS implementation: ComputeMemoryEnginePLL (AtomBios.md 15.2) with COMPUTE_GPUCLK_INPUT_FLAG_DEFAULT_GPUCLK. The post divider is
// ucPllPostDiv of crev 6, ucSclkPostDiv of crev 7 and ucPostDiv of crev 4 (the revisions a GFX7 image has). A null interpreter (no video BIOS
// loaded) gives no divider.
class AmdSiAtomClockDividers final : public IAmdSiClockDividers {
 public:
  AmdSiAtomClockDividers(amd_atom::AmdAtomInterpreter* interpreter, const amd_atom::AmdAtomImage& image) : interpreter_(interpreter), image_(image) {}
  [[nodiscard]] bool post_divider(uint32_t clock_10khz, uint32_t* divider) override;

 private:
  amd_atom::AmdAtomInterpreter* interpreter_;
  const amd_atom::AmdAtomImage& image_;
};

struct VideoClockResult {
  VideoClockStatus status = VideoClockStatus::Done;
  UpllDividers dividers;     // GFX6: the dividers programmed (zeros when the search did not run)
  uint32_t post_div[2] = {}; // GFX7: the post dividers written (UVD: vclk, dclk; VCE: eclk, 0)
  uint32_t failed_register = 0;   // the register whose handshake or status poll timed out (0 otherwise)
};

// What the video engines (AmdSiVideo) need of the clocks: AmdSiVideoClocks, or a test's model.
class IAmdSiVideoClockControl {
 public:
  [[nodiscard]] virtual VideoClockResult set_uvd_clocks(uint32_t vclk_10khz, uint32_t dclk_10khz) = 0;
  [[nodiscard]] virtual VideoClockResult set_vce_clocks(uint32_t evclk_10khz, uint32_t ecclk_10khz) = 0;

 protected:
  IAmdSiVideoClockControl() = default;
  ~IAmdSiVideoClockControl() = default;
};

class AmdSiVideoClocks final : public IAmdSiVideoClockControl {
 public:
  // `reference_10khz`: the PLL reference of the video BIOS (FirmwareInfo usCoreReferenceClock, VbiosFacts::reference_10khz), used on GFX6.
  // `dividers`: the post-divider source, used on GFX7 (may be null on GFX6).
  AmdSiVideoClocks(AmdSiRegisterAccess& access, const ChipInfo& info, uint32_t reference_10khz, IAmdSiClockDividers* dividers)
      : access_(access), info_(info), reference_10khz_(reference_10khz), dividers_(dividers) {}
  AmdSiVideoClocks(const AmdSiVideoClocks&) = delete;
  AmdSiVideoClocks& operator=(const AmdSiVideoClocks&) = delete;

  // UVD: GFX6 13.2 (UPLL), GFX7 13.3 (VCLK then DCLK; a DCLK failure leaves VCLK programmed, as the reference does).
  [[nodiscard]] VideoClockResult set_uvd_clocks(uint32_t vclk_10khz, uint32_t dclk_10khz) override;
  // VCE: GFX6 13.2 (VCEPLL: evclk, ecclk), GFX7 13.3 (ECLK = ecclk; evclk is not used on GFX7).
  [[nodiscard]] VideoClockResult set_vce_clocks(uint32_t evclk_10khz, uint32_t ecclk_10khz) override;

 private:
  struct Pll;
  VideoClockResult set_gfx6_pll(const Pll& pll, uint32_t first, uint32_t second);
  [[nodiscard]] bool handshake(const Pll& pll);
  uint32_t pll_read(const Pll& pll, uint32_t reg);
  void pll_update(const Pll& pll, uint32_t reg, uint32_t mask, uint32_t value);
  VideoClockStatus set_gfx7_clock(uint32_t clock_10khz, uint32_t cntl, uint32_t status, bool poll_first, uint32_t* written,
                                  uint32_t* failed_register);
  [[nodiscard]] bool poll_status(uint32_t status);

  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  uint32_t reference_10khz_;
  IAmdSiClockDividers* dividers_;
};

}  // namespace hardware::amd_si
