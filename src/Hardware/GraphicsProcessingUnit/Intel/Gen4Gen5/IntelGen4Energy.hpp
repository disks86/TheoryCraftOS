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

// The Ironlake energy monitor of docs/Hardware/Intel/Gen4Gen5.md 15.4 (optional: rendering does not depend on it). It programs the
// monitor's weights (steps 1 to 8) and turns its counters into the estimates a platform thermal driver asks for: chipset power, graphics
// dynamic and static power, and the MCH temperature. All arithmetic is the document's integer arithmetic; the pure parts are free
// functions so that the tests can check them against hand-worked values.
//
// Counter wrap (section 19, open): the counters' width is unknown. A sample whose counter (or, for the chipset, whose sum) is below the
// previous one is discarded: it becomes the new baseline and the previous estimate is returned, as 15.4 asks until the width is measured.
//
// Threads: every member function serializes on one mutex (they sleep nowhere, but may be called from several threads).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

// --- PXVFREQ(i) fields (15.3 table): VID 30:24, divider 21:16, post divider 13:12, pre divider 2:0.
constexpr uint8_t pxvfreq_vid(uint32_t v) { return static_cast<uint8_t>((v >> 24) & 0x7F); }
constexpr uint32_t pxvfreq_divider(uint32_t v) { return (v >> 16) & 0x3F; }
constexpr uint32_t pxvfreq_post(uint32_t v) { return (v >> 12) & 0x3; }
constexpr uint32_t pxvfreq_pre(uint32_t v) { return v & 0x7; }

// 15.4 step 4: `divider * 133333 / (pre << post)` kHz. A pre divider of 0 has no frequency (the document gives none): 0.
constexpr uint32_t pxvfreq_khz(uint32_t v) {
  const uint32_t pre = pxvfreq_pre(v);
  return pre == 0 ? 0u : pxvfreq_divider(v) * 133333u / (pre << pxvfreq_post(v));
}

// 15.4 step 4: the point's weight, `vid * vid * (freq / 1000) * 255 / (127 * 127 * 900)` clamped to 0xFF; points 14 and 15 weigh 0.
constexpr uint8_t energy_point_weight(uint32_t point, uint32_t pxvfreq) {
  if (point >= 14) return 0;
  const uint64_t vid = pxvfreq_vid(pxvfreq);
  const uint64_t w = vid * vid * (pxvfreq_khz(pxvfreq) / 1000u) * 255u / (127u * 127u * 900u);
  return static_cast<uint8_t>(w > 0xFF ? 0xFF : w);
}

// The front-side bus value of CSIPLL0 bits 9:0 in kHz of CSI link rate (0x00C: 3200 MHz ... 0x018: 6400 MHz); 0 for a code the
// document does not list.
uint32_t csi_bus_khz(uint16_t csipll0);
// The memory frequency of DDRMPLL1 bits 7:0 in kHz (0x0C: 800 MHz, 0x10: 1066.667, 0x14: 1333.333, 0x18: 1600); 0 for other codes.
uint32_t ddr_khz(uint16_t ddrmpll1);

// The chipset model coefficients of 15.4 for those two values (`m` and `c` stay 0 when no row matches).
struct ChipsetCoefficients {
  uint32_t c_m = 0;     // 0 if the bus value is at most 3200 MHz, 1 if at most 4800 MHz, else 2
  uint32_t t = 0;       // memory frequency in MHz, rounded to the nearest integer
  uint32_t m = 0;
  uint32_t c = 0;
};
ChipsetCoefficients chipset_coefficients(uint32_t bus_khz, uint32_t memory_khz);

// `((m * delta / dt_ms) + c) / 10` mW (dt_ms must not be 0).
constexpr uint64_t chipset_power_formula(const ChipsetCoefficients& k, uint64_t delta, uint64_t dt_ms) {
  return ((uint64_t{k.m} * delta / dt_ms) + k.c) / 10u;
}
// `delta * 1181 / (dt_ms * 10)` mW (dt_ms must not be 0).
constexpr uint64_t graphics_dynamic_formula(uint64_t delta, uint64_t dt_ms) { return delta * 1181u / (dt_ms * 10u); }
// `slope * TR1 / 127 - intercept` degrees C, slope and intercept from TSFS bits 15:8 and 7:0.
constexpr int32_t mch_temperature_formula(uint32_t tsfs, uint8_t tr1) {
  const int32_t slope = static_cast<int32_t>((tsfs >> 8) & 0xFF), intercept = static_cast<int32_t>(tsfs & 0xFF);
  return slope * int32_t{tr1} / 127 - intercept;
}
// The voltage code of a VID: 0 stays 0, 8 to 30 are raised to 31, then `(vid + 2) * 125`; on mobile parts `max(vd - 1125, 0)`.
constexpr uint32_t vid_to_voltage_code(uint8_t vid, bool mobile) {
  if (vid == 0) return 0;
  const uint32_t raised = (vid >= 8 && vid <= 30) ? 31u : vid;
  const uint32_t vd = (raised + 2u) * 125u;
  return mobile ? (vd > 1125u ? vd - 1125u : 0u) : vd;
}
// Graphics static power (mW) for the voltage code `state1`, temperature `t` (degrees C) and the LCFUSE02 factor. Negative results of the
// formula (a small state1) are reported as 0.
uint64_t graphics_static_formula(uint32_t state1, int32_t t, uint8_t fuse);

class IntelGen4Energy {
 public:
  static constexpr uint64_t kMinIntervalUs = 10'000;   // "less than or equal to 10 ms passed": the previous value
  static constexpr uint32_t kPoints = 16;

  IntelGen4Energy(IntelGen4Mmio& mmio, Group group, bool mobile);
  IntelGen4Energy(const IntelGen4Energy&) = delete;
  IntelGen4Energy& operator=(const IntelGen4Energy&) = delete;

  // 15.4 steps 1 to 8, then the first samples (15.3 step 11 takes them again when DRPS starts). Unsupported before Ironlake, Dead if
  // the device answers all-ones.
  [[nodiscard]] MemStatus initialize();
  bool initialized() const;
  // The baseline samples of 15.3 step 11: DMIEC + DDREC + CSIEC with a time stamp, GFXEC with its own time stamp.
  [[nodiscard]] MemStatus take_samples();

  // The estimates. NotReady before initialize().
  [[nodiscard]] MemStatus chipset_power_mw(uint64_t* mw);
  [[nodiscard]] MemStatus graphics_dynamic_mw(uint64_t* mw);
  [[nodiscard]] MemStatus mch_temperature(int32_t* celsius);
  // Static power at the current frequency point (MEMSTAT bits 7:3) and the current MCH temperature.
  [[nodiscard]] MemStatus graphics_static_mw(uint64_t* mw);
  // Dynamic + static.
  [[nodiscard]] MemStatus graphics_power_mw(uint64_t* mw);

  uint8_t fuse() const;
  ChipsetCoefficients coefficients() const;
  uint8_t weight(uint32_t point) const;

 private:
  [[nodiscard]] MemStatus sample_locked();
  [[nodiscard]] MemStatus chipset_locked(uint64_t* mw);
  [[nodiscard]] MemStatus dynamic_locked(uint64_t* mw);
  [[nodiscard]] MemStatus temperature_locked(int32_t* celsius);
  [[nodiscard]] MemStatus static_locked(uint64_t* mw);

  IntelGen4Mmio& mmio_;
  bool ironlake_;
  bool mobile_;
  bool initialized_ = false;
  uint8_t fuse_ = 0;
  ChipsetCoefficients coefficients_;
  uint8_t weights_[kPoints] = {};
  // Chipset counters.
  uint64_t chipset_total_ = 0, chipset_stamp_us_ = 0, chipset_mw_ = 0;
  // Graphics counter.
  uint32_t gfx_count_ = 0;
  uint64_t gfx_stamp_us_ = 0, gfx_mw_ = 0;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::intel_gen4
