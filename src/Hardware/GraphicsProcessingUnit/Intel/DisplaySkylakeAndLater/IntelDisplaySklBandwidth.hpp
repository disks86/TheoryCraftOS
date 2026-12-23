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

// Memory bandwidth, SAGV and QGV points (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.9.4):
//
//   1. build_bw_table()      the derated bandwidth per plane group and QGV point (version 11 and 12+ algorithms, DG2's fixed
//                            point, Battlemage's per-point rule, the version 30+ synthetic peak point) and the PSF points
//   2. bw_required_mbs()     what a configuration needs (+5 % with the IOMMU on 13+)
//   3. choose_points()       versions 11-13: the allowed QGV / PSF masks (one point only when SAGV cannot be tolerated);
//                            14+: the PM demand peak bandwidth (0xFFFF blocks SAGV)
//   4. IntelDisplaySklSagv   SAGV control: pcode 0x21 on 9/10 (with the Skylake "not controlled" case), the QGV restriction of
//                            pcode 0xE on 11-13 with the union-before / new-after order around a plane update
//
// The table is computed once at initialisation; the choice per commit. Not synchronised: the commit path owns the SAGV object.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] BandwidthStatus : uint8_t {
  Ok,
  NotSupported,      // no QGV points on this version (9/10), or SAGV control without SAGV (Broxton, Gemini Lake)
  Unlimited,         // build_bw_table(): the memory type or the points are not in the tables; the bandwidth is not limited
  NoPoint,           // choose_points(): no QGV (or PSF) point provides the bandwidth the configuration needs
  PcodeFailed,       // a pcode transaction failed; IntelDisplaySklSagv::pcode_status() says how
  Rejected,          // pcode refused the QGV restriction (reply field 2)
  TimedOut,          // pcode kept answering "poll again" for 1 ms
};
const char* bandwidth_status_name(BandwidthStatus status);

// The SoC and display parameters of 12.9.4.
struct BwSocParams {
  uint16_t deprogbwlimit_gbs = 0;
  uint8_t derating = 0;        // %
  uint8_t deburst = 0;
  uint16_t displayrtids = 0;
};
[[nodiscard]] bool bw_soc_params(const DisplayInfo& info, DramType type, BwSocParams* out);
// The memory-type parameters (burst length, maximum channels, channel width, de-interleave). False for a type the table lacks.
struct BwMemParams {
  uint8_t t_bl = 0;
  uint8_t max_channels = 0;    // 0: no cap
  uint8_t channel_width = 0;   // bits
  uint8_t deinterleave = 0;
};
[[nodiscard]] bool bw_mem_params(const DisplayInfo& info, DramType type, BwMemParams* out);

inline constexpr uint32_t kBwGroups = 6;
inline constexpr uint8_t kBwNoPlaneLimit = 0xFF;
inline constexpr uint32_t kBwPeakThresholdMbs = 20000;   // the version 30+ synthetic point

struct BwTable {
  uint32_t derated[kBwGroups][kMaxQgvPoints] = {};   // MB/s
  uint32_t peak[kMaxQgvPoints] = {};                 // MB/s
  uint32_t psf_bw[kMaxPsfPoints] = {};
  uint8_t num_planes[kBwGroups] = {};                // the plane limit of each group (kBwNoPlaneLimit: none)
  uint8_t points = 0;                                // QGV points, the synthetic one included
  uint8_t real_points = 0;                           // the points pcode / the registers advertised
  uint8_t psf_points = 0;
  bool limited = false;                              // false: no information, every configuration is allowed
};
// Step 1. `points` / `psf_clocks` as read by IntelDisplaySklMemory. Unlimited leaves `out` with limited = false.
[[nodiscard]] BandwidthStatus build_bw_table(const DisplayInfo& info, const DramInfo& dram, ArrayView<const QgvPoint> points,
                                             ArrayView<const uint8_t> psf_clocks, BwTable* out);
// The bandwidth a configuration with `planes` active planes gets at QGV point `point`: the derated value of the last group whose
// plane limit is >= planes (12+), or of the first group whose limit is <= max(planes, 1) (11). 0 when no group fits.
[[nodiscard]] uint32_t bw_available(const DisplayInfo& info, const BwTable& table, uint32_t planes, uint32_t point);

// One plane's contribution: its adjusted pixel rate (kHz) and bytes per pixel (both colour planes summed for planar formats).
struct PlaneDataRate {
  uint32_t pixel_rate_khz = 0;
  uint8_t cpp = 0;
};
// Step 2: MB/s, rounded up, +5 % when the IOMMU is active on version 13+.
[[nodiscard]] uint32_t bw_required_mbs(const DisplayInfo& info, ArrayView<const PlaneDataRate> planes, bool iommu);

struct QgvChoice {
  uint16_t qgv_allowed = 0;      // versions 11-13: bit per QGV point
  uint8_t psf_allowed = 0;       // bit per PSF point
  uint16_t pm_demand_bw = 0;     // version 14+: the chosen point's peak bandwidth / 100 (0xFFFF: SAGV blocked)
};
// Step 3.
[[nodiscard]] BandwidthStatus choose_points(const DisplayInfo& info, const BwTable& table, uint32_t required_mbs, uint32_t planes,
                                            bool sagv_ok, QgvChoice* out);
// The data word of pcode 0xE for a choice: the advertised points that are NOT allowed, QGV in [7:0], PSF in [10:8].
[[nodiscard]] uint32_t qgv_restriction(const BwTable& table, const QgvChoice& choice);
// The restriction that forces SAGV off (initialisation, a sanitised firmware state): only the highest-bandwidth QGV and PSF points.
[[nodiscard]] uint32_t qgv_restriction_sagv_off(const DisplayInfo& info, const BwTable& table);

class IntelDisplaySklSagv {
 public:
  enum class State : uint8_t { Unknown, Enabled, Disabled, NotControlled };
  static constexpr uint64_t kRestrictTimeoutUs = 1'000, kRestrictPollUs = 10;

  IntelDisplaySklSagv(IntelDisplaySklPcode& pcode, driver::ITimeSource& time, const DisplayInfo& info)
      : pcode_(pcode), time_(time), info_(info) {}

  // Versions 9/10 (pcode 0x21). On Skylake an "illegal command" reply means the firmware does not control SAGV: the state becomes
  // NotControlled, the call reports Ok, and later calls do nothing.
  [[nodiscard]] BandwidthStatus enable();
  [[nodiscard]] BandwidthStatus disable();
  // The 9/10 commit rule: before a commit that cannot tolerate SAGV, disable it; after one that can, enable it.
  [[nodiscard]] BandwidthStatus pre_commit(bool new_tolerates_sagv) { return new_tolerates_sagv ? BandwidthStatus::Ok : disable(); }
  [[nodiscard]] BandwidthStatus post_commit(bool new_tolerates_sagv) { return new_tolerates_sagv ? enable() : BandwidthStatus::Ok; }
  State state() const { return state_; }

  // Versions 11-13 (not DG2's single point any differently): send a restriction (qgv_restriction()) and poll until pcode reports both
  // fields safe (1 ms); "rejected" ends it.
  [[nodiscard]] BandwidthStatus restrict_points(uint32_t restriction);
  // The order around a plane update: the union of the old and new restriction before it, the new one alone after it.
  [[nodiscard]] BandwidthStatus pre_update(uint32_t new_restriction);
  [[nodiscard]] BandwidthStatus post_update(uint32_t new_restriction);
  uint32_t restriction() const { return restriction_; }

  PcodeStatus pcode_status() const { return last_pcode_; }

 private:
  bool has_sagv() const;
  BandwidthStatus finish_9(PcodeStatus status, State on_success);

  IntelDisplaySklPcode& pcode_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  State state_ = State::Unknown;
  uint32_t restriction_ = 0;
  PcodeStatus last_pcode_ = PcodeStatus::Ok;
};

}  // namespace hardware::intel_display_skl
