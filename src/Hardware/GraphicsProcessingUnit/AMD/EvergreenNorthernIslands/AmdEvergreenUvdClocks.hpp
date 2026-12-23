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

// The UVD and VCE clocks of docs/Hardware/AMD/EvergreenNorthernIslands.md 13.1 and 13.2:
//
//   - AmdEvergreenUpll: the discrete chips (Cedar .. Hemlock, Barts, Turks, Caicos, Cayman). The UPLL sequence of 13.1 (bypass, sleep
//     when a clock is 0, the divider search, reset and VCO mode, the feedback/reference/post dividers, the settle waits, the control
//     handshakes, the switch to the PLL). The search and the handshake are RadeonKmsCore's (`upll_dividers`, `upll_control_request`).
//   - AmdEvergreenIgpUvdClocks: Palm, Sumo, Sumo2 (and Aruba, which has the same registers): VCLK then DCLK from the ATOM engine-PLL
//     post divider, each polled for its status bit, the frequencies recorded in CG_SCRATCH1.
//   - set_vce_clocks: Aruba's ECCLK (13.2).
//
// Clocks are in 10 kHz units, as RadeonKmsCore's IAmdRadeonUvdClocks gives them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"

namespace hardware::amd_evergreen {

namespace uvd_clock {
inline constexpr uint64_t kUpllResetWaitUs = 1000;        // step 4
inline constexpr uint64_t kUpllSettleUs = 15'000;         // step 6, twice
inline constexpr uint64_t kUpllSwitchUs = 100'000;        // step 6, after the source switch
inline constexpr uint32_t kSourceBypass = 1, kSourcePll = 2;
inline constexpr uint32_t kIspare9Threshold = 307200;     // step 5: UPLL_SPARE_ISPARE9 from this feedback divider on
inline constexpr uint32_t kStatusPolls = 100;
inline constexpr uint64_t kStatusPollUs = 10'000;
// AtomBios.md 15.2: ComputeMemoryEnginePLL's clock type for the engine PLL (COMPUTE_ENGINE_PLL_PARAM), in bits 31:24 of the V3 clock.
inline constexpr uint32_t kComputeEnginePllParam = 2;
}  // namespace uvd_clock

// 13.1: the UVD ring packet forms the driver uses: 2.2 (fence and semaphore) on Evergreen, Fusion and BTC, the 3.1 semaphore (0x80 in
// UVD_SEMA_CMD) on Cayman and Aruba. RadeonKmsCore's own uvd_version() counts Palm, Sumo and BTC as 3.1 for the block itself (the chip
// id and the cache windows, which are the same in both), so the packets are built with this form instead.
inline amd_radeon::UvdVersion uvd_packet_form(const AmdEvergreenChip& chip) {
  return chip.uvd_semaphore_31() ? amd_radeon::UvdVersion::V3_1 : amd_radeon::UvdVersion::V2_2;
}

// The ATOM engine-PLL divider computation (AtomBios.md 15.2, ComputeMemoryEnginePLL): the post divider for a clock.
class IAmdEvergreenEnginePll {
 public:
  // `clock_10khz` at most 24 bits. False when the BIOS has no such table, its revision has no known form, or the table failed.
  [[nodiscard]] virtual bool engine_post_divider(uint32_t clock_10khz, uint32_t* divider) = 0;

 protected:
  IAmdEvergreenEnginePll() = default;
  ~IAmdEvergreenEnginePll() = default;
};

// Over RadeonKmsCore's ATOM runner: crev 2, 3 and 5 take the V3 form (clock type << 24 | clock, the post divider in byte 5), crev 4
// (the Fusion APUs) the V4 form (the clock in bits 23:0, the post divider in byte 3).
class AmdEvergreenAtomEnginePll final : public IAmdEvergreenEnginePll {
 public:
  explicit AmdEvergreenAtomEnginePll(amd_radeon::IAmdRadeonAtomRunner& runner) : runner_(runner) {}
  [[nodiscard]] bool engine_post_divider(uint32_t clock_10khz, uint32_t* divider) override;
  amd_radeon::AtomCall last_call() const { return last_; }

 private:
  amd_radeon::IAmdRadeonAtomRunner& runner_;
  amd_radeon::AtomCall last_ = amd_radeon::AtomCall::Ok;
};

enum class UpllResult : uint8_t {
  Ok,
  Asleep,          // a clock was 0: the PLL is asleep in bypass
  NoDividers,      // the search found nothing (left in bypass)
  NoAcknowledge,   // a control handshake timed out
  NoReference,     // the SPLL reference frequency is unknown (0)
};

class AmdEvergreenUpll final : public amd_radeon::IAmdRadeonUvdClocks {
 public:
  // `spll_reference_10khz`: the SPLL reference frequency of the ATOM FirmwareInfo table.
  AmdEvergreenUpll(AmdEvergreenHardware& hw, uint32_t spll_reference_10khz) : hw_(hw), reference_(spll_reference_10khz) {}
  // 13.1's sequence. True for Ok and Asleep.
  [[nodiscard]] bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override;
  UpllResult last_result() const { return last_; }
  const amd_radeon::UpllDividers& last_dividers() const { return dividers_; }

 private:
  [[nodiscard]] bool finish(UpllResult result);
  AmdEvergreenHardware& hw_;
  uint32_t reference_;
  UpllResult last_ = UpllResult::Ok;
  amd_radeon::UpllDividers dividers_;
};

class AmdEvergreenIgpUvdClocks final : public amd_radeon::IAmdRadeonUvdClocks {
 public:
  AmdEvergreenIgpUvdClocks(AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll) : hw_(hw), pll_(pll) {}
  // VCLK then DCLK; stops at the first failure (no divider, or the status bit did not come up), and CG_SCRATCH1 records the clocks
  // that were set (the other half keeps its old value).
  [[nodiscard]] bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override;

 private:
  [[nodiscard]] bool set_clock(uint32_t clock, uint32_t control, uint32_t status);
  AmdEvergreenHardware& hw_;
  IAmdEvergreenEnginePll& pll_;
};

// 13.2 (Aruba): ECCLK from the engine-PLL post divider (EVCLK is not used): status poll, the divider with direct control off, status
// poll. False when the chip has no VCE, no divider was found, or a status poll timed out.
[[nodiscard]] bool set_vce_clocks(AmdEvergreenHardware& hw, IAmdEvergreenEnginePll& pll, uint32_t evclk, uint32_t ecclk);

}  // namespace hardware::amd_evergreen
