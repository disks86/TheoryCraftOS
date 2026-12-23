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

// The power side of the GMU-wrapper parts of the Adreno A6xx: the A610, the A702/A704, the A619 "holi" and the A612, which mainline Linux drives
// through the same wrapper callbacks (docs/Hardware/Qualcomm/AdrenoA6xx.md 7.1 steps 4-5, 15.2, 15.6 step 3).
//
//   power_up    15.2 resume steps 1-4 through adreno_gmu::AdrenoGmuWrapperPower: the OPP at the target rate (the lowest at or above it), the
//               wrapper node's `cx` and `gx` domains, the GPU node's clocks then the wrapper node's, and on the holi SPTPRAC. A SPTPRAC that does not
//               report on fails the power-up and everything is turned off again (Linux fails its resume there). Step 5's system cache does not
//               exist on wrapper parts (9.6 step 1: no RPMh, no LLC slice), so none is activated.
//   power_down  15.2 suspend steps 1-4: the bus halt with GX (15.5), the holi SPTPRAC off, the clocks, GX, the OPP and CX released. Step 5 (the
//               read-pointer shadow) is the device core's.
//   force_off   15.6 step 3: power_down() if the GPU is still up, then the CX domain forced off and its collapse awaited (up to 1 s) through the
//               platform's adreno_gmu::IAdrenoGmuDomains. Without a domain provider the collapse is not confirmed: last_collapse() says
//               Unsupported, and recovery goes on with the power-up (the status file records it).
//
// The OPP table. The OPP entries are child nodes of the `operating-points-v2` table, which driver::IPlatformBus does not list (they have no
// compatible). Until the integrator adds child-node access (status file, integration request R4) the table is built from the `core` clock's
// current rate: one level besides the 0 Hz level, so the target is that rate. wrapper_frequency_table() builds it.
//
// Not locked: the device core calls these from its serialized start, suspend, resume, recovery and stop paths.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

namespace hardware::adreno_a6xx {

// The GPU node's core clock (4.2: `core`, the GX GFX3D clock).
inline constexpr StringView kCoreClock = "core";
// The CX domain of the wrapper node (4.1: `power-domains` cx and gx).
inline constexpr StringView kCxDomain = "cx";

// The frequency table of a wrapper part from the `core` clock's current rate: entry 0 the 0 Hz level, entry 1 that rate. False when the platform
// reports no rate (0): there is then no operating point to set.
[[nodiscard]] bool wrapper_frequency_table(driver::IResourceControl& resources, const driver::PlatformDevice& gpu, adreno_gmu::FrequencyTable* out);

struct WrapperPowerConfig {
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;
  ChipInfo chip;
  driver::ITimeSource* time = nullptr;
  adreno_gmu::GmuPlatform platform;          // resources, the wrapper node (`gmu`), the GPU node, the optional domain provider
  adreno_gmu::FrequencyTable table;          // at least the 0 Hz level and one point
  uint64_t target_hz = 0;                    // 15.2 resume step 1: the OPP chosen is the lowest at or above it (the highest when none is)
  bool complete() const { return map && chip.entry && chip.gmu && time && platform.complete() && table.count >= 2; }
};

enum class WrapperFailure : uint8_t {
  None,
  Config,     // the configuration is incomplete
  Resource,   // a resource call failed (resource() says which status)
  Sptprac,    // the holi SPTPRAC did not report on within 100 us
};
const char* wrapper_failure_name(WrapperFailure failure);

class AdrenoA6xxWrapperPower final : public IAdrenoA6xxPower {
 public:
  explicit AdrenoA6xxWrapperPower(const WrapperPowerConfig& config);
  AdrenoA6xxWrapperPower(const AdrenoA6xxWrapperPower&) = delete;
  AdrenoA6xxWrapperPower& operator=(const AdrenoA6xxWrapperPower&) = delete;
  ~AdrenoA6xxWrapperPower() = default;

  // IAdrenoA6xxPower. power_up() on a powered GPU changes nothing and succeeds.
  [[nodiscard]] bool power_up() override;
  void power_down() override;
  void force_off() override;

  bool powered() const { return wrapper_.powered(); }
  WrapperFailure last_failure() const { return failure_; }
  driver::ResourceStatus last_resource() const { return resource_; }
  // The bus halt of the last power-down (15.5: a timeout is reported, the power-down goes on).
  const adreno_gmu::HaltReport& last_halt() const { return halt_; }
  // The CX collapse of the last force_off(): Ok, Timeout, or Unsupported without a domain provider.
  driver::ResourceStatus last_collapse() const { return collapse_; }
  // The holi SPTPRAC did not report off at the last power-down (the power-down went on).
  bool sptprac_off_failed() const { return sptprac_off_failed_; }
  uint32_t power_ups() const { return ups_; }

 private:
  WrapperPowerConfig config_;
  adreno_gmu::AdrenoGmuWrapperPower wrapper_;
  WrapperFailure failure_ = WrapperFailure::None;
  driver::ResourceStatus resource_ = driver::ResourceStatus::Ok;
  adreno_gmu::HaltReport halt_{};
  driver::ResourceStatus collapse_ = driver::ResourceStatus::Ok;
  bool sptprac_off_failed_ = false;
  uint32_t ups_ = 0;
};

}  // namespace hardware::adreno_a6xx
