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

// The video clocks of the `radeon` generations (docs/Hardware/AMD/VideoCodecs.Legacy.md 2.4 and 1.10): the UPLL divider search, the
// UVD clock routines of R600-RS880, RV770, Evergreen / Northern Islands / SI, Sumo / Palm / Aruba and CIK, the VCE clocks (the SI VCE
// PLL, the CIK and Aruba ECLK), the VCE idle policy (radeon_vce_note_usage / idle work) and the Kaveri SMU messages for VCE.
//
// Clock values are in 10 kHz units throughout (the driver's). The SMC index space, the AtomBIOS divider query and the SMU message
// mailbox belong to the GPU family unit and are reached through AmdVideoClockPlatform. Not thread-safe: the family unit serialises
// clock changes (radeon holds its PM lock around them).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"

namespace hardware::amd_video {

// --- Divider search (2.4)

struct UpllParams {
  uint32_t vco_min = 0, vco_max = 0;   // 10 kHz
  uint32_t fb_factor = 0;              // feedback divider = VCO x factor / reference
  uint32_t fb_mask = 0;                // the largest feedback divider the register holds
  uint32_t pd_min = 0, pd_max = 0;     // post divider range
  uint32_t pd_even = UINT32_MAX;       // a post divider above this must be even (UINT32_MAX: never)
};
struct UpllDividers {
  uint32_t fb_div = 0, vclk_div = 0, dclk_div = 0;
};
// False when no candidate exists, either clock is 0, the reference is 0 or the parameters are inconsistent (vco_min > vco_max, a zero
// factor or pd_max < pd_min).
[[nodiscard]] bool upll_dividers(const UpllParams& params, uint32_t reference, uint32_t vclk, uint32_t dclk, UpllDividers* out);

// The rows of the 2.4 parameter table. R600-RS880 take their factor from the reference (34 with a 100 MHz reference, else 4).
UpllParams upll_params_r600(uint32_t reference);
inline constexpr UpllParams kUpllParamsRv770{50000, 160000, 43663, 0x03FFFFFE, 1, 30, UINT32_MAX};
inline constexpr UpllParams kUpllParamsEvergreen{125000, 250000, 16384, 0x03FFFFFF, 0, 128, 5};   // also SI UVD and the SI VCE PLL
// The REF_DIV R600-RS880 write: 33 with a 100 MHz (10000) reference, else 3.
constexpr uint32_t upll_r600_ref_div(uint32_t reference) { return reference == 10000 ? 33 : 3; }

// --- What the family unit provides

enum class AtomDividerMode : uint8_t {
  EnginePll,         // COMPUTE_ENGINE_PLL_PARAM (Sumo, Palm, Aruba)
  DefaultGpuClock,   // the "default GPU clock" input flag (CIK)
};

class AmdVideoClockPlatform {
 public:
  // The SMC index space (SI VCE PLL, CIK clock control).
  virtual uint32_t smc_read(uint32_t address) = 0;
  virtual void smc_write(uint32_t address, uint32_t value) = 0;
  // The AtomBIOS divider query (AtomBios.md): the post divider for a clock; false when the table refuses.
  [[nodiscard]] virtual bool atom_post_divider(AtomDividerMode mode, uint32_t clock, uint32_t* post_divider) = 0;
  // A message to the SMU (Kaveri/Kabini/Mullins PPSMC mailbox), with an argument when `has_argument`; false when the SMU does not
  // answer OK.
  [[nodiscard]] virtual bool smu_message(uint16_t message, bool has_argument, uint32_t argument) = 0;

 protected:
  AmdVideoClockPlatform() = default;
  ~AmdVideoClockPlatform() = default;
};

enum class ClockStatus : uint8_t {
  Ok,
  BadConfig,         // the routine does not apply, or a clock / reference is out of range: nothing was written
  NoDividers,        // the divider search found no candidate: the PLL is left on its bypass clock
  HandshakeTimeout,  // CTLACK / CTLACK2 never both read set
  StatusTimeout,     // a CG_*CLK_STATUS bit never set
  AtomRefused,       // the AtomBIOS divider query failed
  SmuRefused,        // the SMU did not acknowledge a message
  RegisterFault,     // an MMIO register lies outside the space
};
const char* clock_status_name(ClockStatus status);

// --- UVD clocks (2.4)

enum class UvdClockRoutine : uint8_t {
  R600,        // R600 to RV635 (r600_set_uvd_clocks without the RS780 extras)
  Rs780,       // RS780, RS880: the R600 routine with the GFX macro bypass and REFCLK_SRC_SEL
  Rv770,       // RV770, RV710, RV730
  Evergreen,   // RV740, Evergreen, Northern Islands except Aruba
  Si,          // Tahiti to Oland
  Sumo,        // Sumo, Sumo2, Palm, Aruba (AtomBIOS dividers, MMIO)
  Cik,         // Bonaire, Hawaii, Kaveri, Kabini, Mullins (AtomBIOS dividers, SMC)
};

struct UvdClockRequest {
  UvdClockRoutine routine = UvdClockRoutine::Evergreen;
  uint32_t vclk = 0, dclk = 0;     // 0/0 parks the PLL (or leaves it in bypass on SI)
  uint32_t reference = 0;          // the SPLL reference clock from the VBIOS (PLL routines only)
  bool fb_div_shift = false;       // R600 routine: RV670, RV620, RV635 halve the feedback divider instead of setting bit 0
};

class AmdVideoRadeonClocks {
 public:
  AmdVideoRadeonClocks(AmdVideoRegisters& regs, AmdVideoClockPlatform& platform, driver::ITimeSource& time)
      : regs_(regs), platform_(platform), time_(time) {}

  [[nodiscard]] ClockStatus set_uvd_clocks(const UvdClockRequest& request);
  // SI: the VCE PLL in the SMC space (1.10), with the Evergreen divider search.
  [[nodiscard]] ClockStatus set_si_vce_clocks(uint32_t evclk, uint32_t ecclk, uint32_t reference);
  // CIK (SMC) and Aruba (MMIO): ECCLK only, through the AtomBIOS divider; EVCLK is not set on these.
  [[nodiscard]] ClockStatus set_cik_vce_clocks(uint32_t ecclk);
  [[nodiscard]] ClockStatus set_aruba_vce_clocks(uint32_t ecclk);

  struct Pll;   // the register set of one Evergreen-style PLL (internal)

 private:
  [[nodiscard]] ClockStatus evergreen_pll(const Pll& pll, uint32_t a, uint32_t b, uint32_t reference);
  [[nodiscard]] ClockStatus rv770(const UvdClockRequest& request);
  [[nodiscard]] ClockStatus r600(const UvdClockRequest& request);
  [[nodiscard]] ClockStatus atom_clock(bool smc, AtomDividerMode mode, uint32_t clock, uint32_t cntl, uint32_t status, bool wait_first);
  [[nodiscard]] ClockStatus handshake(bool smc, uint32_t cntl);
  [[nodiscard]] bool wait_status(bool smc, uint32_t address);
  uint32_t rd(bool smc, uint32_t address);
  void wr(bool smc, uint32_t address, uint32_t value);
  void upd(bool smc, uint32_t address, uint32_t mask, uint32_t value);
  [[nodiscard]] ClockStatus done(ClockStatus status) const;

  AmdVideoRegisters& regs_;
  AmdVideoClockPlatform& platform_;
  driver::ITimeSource& time_;
};

// --- VCE power (1.10)

inline constexpr uint32_t kVceIdleTimeoutUs = 1'000'000;            // the idle timer, re-armed on every submission
inline constexpr uint32_t kVceBusyEvclk = 53300, kVceBusyEcclk = 40000;
inline constexpr uint16_t kSmuVcePowerOff = 0x10E, kSmuVcePowerOn = 0x10F, kSmuVceDpmEnable = 0x15A, kSmuVceDpmDisable = 0x15B,
                          kSmuVceDpmSetEnabledMask = 0x12E;

enum class VcePowerAction : uint8_t {
  None,
  DpmEnable,          // radeon_dpm_enable_vce(true): the VCE power level AC_ALL
  DpmDisable,
  ClocksOn,           // radeon_set_vce_clocks(53300, 40000)
  ClocksOff,          // radeon_set_vce_clocks(0, 0)
};

// The idle policy of radeon_vce_note_usage and its idle work. Times in microseconds from the caller's clock.
class VceIdlePolicy {
 public:
  explicit VceIdlePolicy(bool dpm) : dpm_(dpm) {}
  // A submission: re-arms the timer; the action brings the clocks up when the engine was idle.
  VcePowerAction note_usage(uint64_t now_us);
  // The timer fired: with no fence outstanding on either VCE ring the clocks go down; otherwise the timer is re-armed (None).
  VcePowerAction timer(uint64_t now_us, uint32_t outstanding_fences);
  bool armed() const { return armed_; }
  uint64_t deadline_us() const { return deadline_; }
  bool idle() const { return idle_; }

 private:
  bool dpm_;
  bool idle_ = true;
  bool armed_ = false;
  uint64_t deadline_ = 0;
};

// Suspend fails (-EINVAL in radeon) while a VCE handle is open.
constexpr bool vce_can_suspend(uint32_t open_handles) { return open_handles == 0; }

// Kaveri/Kabini/Mullins: VCE power gating and VCE DPM through the SMU. Ungating must be followed by the VCE 2.0 resume and start
// (AmdVideoVce), which the caller runs.
[[nodiscard]] ClockStatus kv_vce_power_gate(AmdVideoClockPlatform& platform, bool gate);
[[nodiscard]] ClockStatus kv_vce_dpm(AmdVideoClockPlatform& platform, bool enable, uint32_t enabled_level_mask);

}  // namespace hardware::amd_video
