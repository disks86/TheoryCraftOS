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

// GT frequency around a GuC load (docs/Hardware/Intel/GuCHuC.md 15.1, 7.4, 16.1 "GuC boot slow"): the fused limits (RP0, RP1, RPn, RPe,
// RPa) read once with forcewake held, the actual frequency, the direct software frequency request (RP_CONTROL / RPNSWREQ) the host makes
// before every load (the workaround-capped RP0) and at unload (min(cap, RPe)), and the forcewake the whole load runs under (5 "Forcewake":
// the shim, GDRST, the DMA registers and SOFT_SCRATCH need the GT domain; loading and resetting hold all domains).
//
// Forcewake belongs to the GT's memory and register code (MemoryAndSubmission), so this unit takes it through IUcForcewake.
//
// The register offsets below are the few that 15.1 names in its text (not in a register table, so they are not generated).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

namespace freq_reg {
inline constexpr uint32_t kMtlRpStateCap = 0x138000;       // 12.70+, primary GT: 8:0 RP0, 24:16 RPn (50/3 MHz)
inline constexpr uint32_t kMtlGtRpa = 0x138008;            // 8:0
inline constexpr uint32_t kMtlGtRpe = 0x13800C;            // 8:0
inline constexpr uint32_t kMtlMediapStateCap = 0x138020;   // 12.70+, media GT
inline constexpr uint32_t kMtlMpa = 0x138028;
inline constexpr uint32_t kMtlMpe = 0x13802C;
inline constexpr uint32_t kRpStateCap = 0x145998;          // Tiger Lake .. DG2: 7:0 RP0, 15:8 RP1, 23:16 RPn (50 MHz)
inline constexpr uint32_t kPvcRpStateCap = 0x281014;
inline constexpr uint32_t kFreqInfoRec = 0x145EF0;         // 15:8 RPe, 31:16 RPa (50 MHz)
inline constexpr uint32_t kMtlMirrorTargetWp1 = 0xC60;     // 12.70+: 8:0 actual frequency (50/3 MHz)
inline constexpr uint32_t kGtPerfStatus = 0x1381B4;        // earlier: 19:11 actual frequency (50/3 MHz)
inline constexpr uint32_t kRpControl = 0xA024;             // 10:9 control mode (2 = software)
inline constexpr uint32_t kRpnswreq = 0xA008;              // 31:23 requested ratio (50/3 MHz)
}  // namespace freq_reg

// 50/3 MHz units to MHz and back, rounded to the nearest.
constexpr uint32_t uc_ratio_to_mhz(uint32_t ratio) { return (ratio * 50 + 1) / 3; }
constexpr uint32_t uc_mhz_to_ratio(uint32_t mhz) { return (mhz * 3 + 25) / 50; }

struct UcFusedFrequencies {
  uint32_t rp0_mhz = 0, rp1_mhz = 0, rpn_mhz = 0, rpe_mhz = 0, rpa_mhz = 0;   // rp1 is 0 where the register has none (12.70+)
};

// Reads the fused limits of this GT (with forcewake held by the caller). False on Gen9 and Gen11, whose registers the document does not
// give (the request below still works there; the caller then has no RP0 and skips it).
[[nodiscard]] bool uc_read_fused_frequencies(driver::IRegisterSpace& gt, const UcPlatform& p, UcFusedFrequencies* out);
// The actual GT frequency in MHz.
uint32_t uc_actual_frequency_mhz(driver::IRegisterSpace& gt, const UcPlatform& p);

// Wa_22019338487's cap on this GT: min(RP0, 800 MHz) on a media GT, min(RP0, 2133 MHz) on the primary GT; RP0 where it does not apply.
uint32_t uc_frequency_cap_mhz(const UcPlatform& p, const UcFusedFrequencies& fused);
// What the host requests before a GuC load (the capped RP0) and at unload (min(cap, RPe)).
inline uint32_t uc_load_frequency_mhz(const UcPlatform& p, const UcFusedFrequencies& fused) { return uc_frequency_cap_mhz(p, fused); }
inline uint32_t uc_unload_frequency_mhz(const UcPlatform& p, const UcFusedFrequencies& fused) {
  const uint32_t cap = uc_frequency_cap_mhz(p, fused);
  return fused.rpe_mhz < cap ? fused.rpe_mhz : cap;
}

inline constexpr uint64_t kRpRequestSettleUs = 100;   // "wait 100..300 us" after the request
// RP_CONTROL 10:9 = 2 (software), RPNSWREQ 31:23 = the ratio, 100 us, RP_CONTROL 10:9 = 0.
void uc_request_frequency(driver::IRegisterSpace& gt, driver::ITimeSource& time, uint32_t mhz);

class IUcForcewake {
 public:
  // Wakes every domain (GT, render, media, GSC) and waits for the acknowledgements. False: a domain did not wake.
  [[nodiscard]] virtual bool get_all() = 0;
  virtual void put_all() = 0;

 protected:
  ~IUcForcewake() = default;
};

// Holds all forcewake domains for its lifetime.
class UcForcewakeHold {
 public:
  explicit UcForcewakeHold(IUcForcewake& forcewake) : forcewake_(forcewake), held_(forcewake.get_all()) {}
  ~UcForcewakeHold() {
    if (held_) forcewake_.put_all();
  }
  UcForcewakeHold(const UcForcewakeHold&) = delete;
  UcForcewakeHold& operator=(const UcForcewakeHold&) = delete;
  bool held() const { return held_; }

 private:
  IUcForcewake& forcewake_;
  bool held_;
};

enum class UcBootStep : uint8_t { None, Forcewake, Reset, HucUpload, GucLoad };

struct UcBootResult {
  UcLoadError error = UcLoadError::None;
  UcBootStep failed_step = UcBootStep::None;
  UcGucStatus status;
  bool forcewake_timeout = false;
};

// The load of 7.1 step 6.1/6.3 under forcewake: all domains held, the GT frequency raised to the load frequency (when `fused` is given),
// the GuC reset, the HuC uploaded (when `huc` is given), the GuC uploaded and booted. Forcewake is released on every path.
[[nodiscard]] UcBootResult uc_boot_guc(UcLoader& loader, IUcForcewake& forcewake, driver::IRegisterSpace& gt, driver::ITimeSource& time,
                                       const UcPlatform& p, const UcFusedFrequencies* fused, const UcUpload* huc, const UcUpload& guc,
                                       const uint32_t (&params)[kBootParamCount]);

}  // namespace hardware::intel_uc
