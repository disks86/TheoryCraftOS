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

// The CD clock (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.8): the operating points per platform and reference, the minimum a
// pipe needs and the voltage level, Skylake-class DPLL0 programming, the Broxton/Gemini Lake and version 11+ CD PLL with its CD2X
// divider, crawl and squash (with the mid point), the firmware read-out and start-up, the pcode notifications around a change, the
// audio time-stamp divider (13+), the MDCLK/CDCLK ratio (20+, through IntelDisplaySklDbuf), and the PCH raw clock (12.8.6).
//
// Not synchronised: the display's commit path owns it. The caller pauses PSR and AUX/GMBUS traffic around set() (12.8.5). The waits
// may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

struct CdclkPoint {
  uint32_t cdclk_khz;
  uint8_t ratio;        // CD PLL ratio (vco = reference x ratio); Skylake class: unused
  uint16_t waveform;    // squash waveform; 0: none
};

struct CdclkConfig {
  uint32_t cdclk_khz = 0;
  uint32_t vco_khz = 0;        // 0: the PLL is off and the CD clock is the reference (bypass)
  uint32_t ref_khz = 0;
  uint16_t waveform = 0;       // 0: no squashing
  uint8_t voltage = 0;
  bool operator==(const CdclkConfig&) const = default;
};

// The display reference of the CD clock: 19.2 MHz on Broxton/Gemini Lake, 24 MHz on Skylake class, the strap on 11+ (DisplayInfo).
[[nodiscard]] uint32_t cdclk_reference_khz(const DisplayInfo& info);
// The operating points of 12.8.4 for the platform and reference (empty for Skylake class, which uses cdclk_skl_points()).
[[nodiscard]] ArrayView<const CdclkPoint> cdclk_points(const DisplayInfo& info, uint32_t ref_khz);
// Skylake class: the four frequencies of a VCO (8100000 or 8640000 kHz), in CDCLK_CTL [27:26] order 0..3 = 450/540/337.5/675 class.
[[nodiscard]] uint32_t cdclk_skl_frequency(uint32_t vco_khz, uint32_t freq_select);
// The platform maximum of 12.8.1 (version 9: from the fuse code of 1.4 and the VCO).
[[nodiscard]] uint32_t cdclk_max_khz(const DisplayInfo& info, uint32_t ref_khz, uint32_t vco_khz = 8100000);
// The voltage level of 12.8.1.
[[nodiscard]] uint8_t cdclk_voltage_level(const DisplayInfo& info, uint32_t cdclk_khz);
// CDCLK_CTL [10:0]: round((cdclk - 1000) / 500).
[[nodiscard]] constexpr uint32_t cdclk_decimal(uint32_t cdclk_khz) { return cdclk_khz < 1000 ? 0u : (cdclk_khz - 1000u + 250u) / 500u; }
// cdclk = vco x popcount(waveform) / (16 x divider): the CD2X divider (2, 3, 4 or 8) for a configuration, 0 if none fits.
[[nodiscard]] uint32_t cdclk_divider(uint32_t vco_khz, uint32_t cdclk_khz, uint16_t waveform);

// What one pipe needs (12.8.1).
struct CdclkPlaneLoad {
  uint32_t h_scale_16 = 1u << 16;   // horizontal downscale factor, 16.16, at least 1.0
  uint32_t v_scale_16 = 1u << 16;
  uint8_t bytes_per_pixel = 4;      // 8 for 64-bit formats
  bool cursor = false;
};
struct CdclkPipeLoad {
  uint32_t pixel_rate_khz = 0;
  ArrayView<const CdclkPlaneLoad> planes;
  uint32_t other_min_khz = 0;       // FBC, DSI, DSC needs (12.10, 12.15, 12.16.3)
  bool audio = false;
  bool dp_hbr2_4_lanes = false;     // DP at HBR2 or above on 4 lanes (WA #1144 / #1145)
};
[[nodiscard]] uint32_t cdclk_pipe_minimum(const DisplayInfo& info, const CdclkPipeLoad& load);
// The configuration for a minimum: the lowest table frequency not below `min_khz`, at most the platform maximum. `active_pipes` counts
// for Gemini Lake's 2 x 96 MHz floor. `vco_khz` chooses the Skylake-class VCO (8100000 or 8640000). False when nothing fits.
[[nodiscard]] bool cdclk_choose(const DisplayInfo& info, uint32_t ref_khz, uint32_t min_khz, uint32_t active_pipes, uint32_t vco_khz,
                                CdclkConfig* out);
// The configuration programmed when nothing else is known: the lowest point (start-up), or the bypass (uninit).
[[nodiscard]] CdclkConfig cdclk_lowest(const DisplayInfo& info, uint32_t ref_khz, uint32_t vco_khz = 8100000);
[[nodiscard]] CdclkConfig cdclk_bypass(const DisplayInfo& info, uint32_t ref_khz);
// 12.8.5: whether old -> new can be done with pipes running (squash only, crawl, crawl + squash, or a synchronised divider change).
[[nodiscard]] bool cdclk_change_without_modeset(const DisplayInfo& info, const CdclkConfig& old_config, const CdclkConfig& new_config);
// Crawl / squash capabilities (12.8.4).
[[nodiscard]] bool cdclk_has_crawl(const DisplayInfo& info);
[[nodiscard]] bool cdclk_has_squash(const DisplayInfo& info);

enum class [[nodiscard]] CdclkStatus : uint8_t { Ok, NotInTable, PllTimeout, PcodeFailed, PmDemand, DeviceNotAnswering };
const char* cdclk_status_name(CdclkStatus status);

class ICdclkHooks {
 public:
  // Waits for the next vblank of `pipe` (a CD2X divider change synchronised to it takes effect there).
  virtual void wait_vblank(uint8_t pipe) = 0;

 protected:
  ~ICdclkHooks() = default;
};

class IntelDisplaySklCdclk {
 public:
  static constexpr uint64_t kPllTimeoutUs = 1'000, kDpll0LockUs = 5'000, kPcodeReadyMs = 3, kBxtPcodeTimeoutUs = 2'000;
  static constexpr uint8_t kNoPipe = 0xFF;

  // `dbuf` (version 20+) receives the MDCLK/CDCLK ratio; may be null below version 20.
  IntelDisplaySklCdclk(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklPcode& pcode,
                       IntelDisplaySklDbuf* dbuf, ICdclkHooks& hooks);

  // What the hardware runs now (12.8.3 / 12.8.4 read-out). DeviceNotAnswering on all-ones.
  [[nodiscard]] CdclkStatus read_out(CdclkConfig* out);
  // Start-up: keep the firmware's configuration when it is valid (a wrong decimal alone is corrected in place), else program the lowest
  // point. *kept says which.
  [[nodiscard]] CdclkStatus init(bool* kept = nullptr);
  // Uninit / suspend: the bypass.
  [[nodiscard]] CdclkStatus uninit();
  // A change with the notifications of 12.8.5. `sync_pipe` is the one active pipe for a synchronised divider change (kNoPipe: none);
  // `active_pipes` the pipe count (DG2's pcode word); `mbus_joined` for the version 20+ ratio fields.
  [[nodiscard]] CdclkStatus set(const CdclkConfig& config, uint8_t sync_pipe = kNoPipe, uint8_t active_pipes = 0, bool mbus_joined = false);
  const CdclkConfig& current() const { return current_; }

  // 12.8.6: programs (or, on Sunrise Point, reads) the PCH raw clock; *khz gets its frequency.
  [[nodiscard]] CdclkStatus program_rawclk(PchType pch, uint32_t* khz);

 private:
  CdclkStatus program(const CdclkConfig& config, uint8_t pipe);
  CdclkStatus program_skl(const CdclkConfig& config);
  CdclkStatus program_bxt_step(const CdclkConfig& config, uint8_t pipe);
  uint32_t expected_ctl(const CdclkConfig& config, uint8_t pipe) const;
  CdclkStatus notify_before(const CdclkConfig& config, uint8_t active_pipes);
  CdclkStatus notify_after(const CdclkConfig& config, const CdclkConfig& old, uint8_t active_pipes);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklPcode& pcode_;
  IntelDisplaySklDbuf* dbuf_;
  ICdclkHooks& hooks_;
  CdclkConfig current_;
  uint8_t pipes_ = 0;
};

}  // namespace hardware::intel_display_skl
