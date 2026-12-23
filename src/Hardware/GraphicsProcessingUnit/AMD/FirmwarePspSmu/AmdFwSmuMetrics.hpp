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

// Named sensor readings from the swsmu metrics table (docs/Hardware/AMD/FirmwarePspSmu.md sections 15.4 and 15.5: "temperatures come
// from the metrics table", "from Sienna Cichlid on, fan readings come from the metrics table"), over the layouts of the table companions
// (AmdFwSmuTables.hpp). Per back end the reader knows:
//   - which layout the firmware writes: Navi 1x legacy / current and Navi 12 legacy / current by MP1 version and firmware version, the
//     Sienna Cichlid class V1 / V2 / V3 by MP1 version and firmware version, Van Gogh legacy below driver interface 3, the 13.0.6-class
//     V0 / V1 / V2 and the 13.0.12 static-metrics table by firmware version and APU, one layout elsewhere;
//   - which field holds each temperature and the fan reading, and the field's unit: whole degrees C (dGPUs of MP1 11 to 14), hundredths of
//     a degree (the APUs' GfxTemperature / SocTemperature), Q10 fixed point (13.0.6 class, 15.0.8); the fan in RPM, and on 13.0.0, 13.0.7
//     and 14.0.2 the PWM in percent.
// These facts are not in the document; they come from the reference driver (read only, not copied) and are listed in the status file.
// Readings are returned in millidegrees C, RPM, and PWM 0 to 255.
//
// The reader resolves every field once (init), so a read is a bounds-checked load. The caller fetches the table through SmuMetricsCache
// and calls init again after a firmware reload (the layout depends on the firmware version).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

enum class MetricsSensor : uint8_t {
  EdgeTemperature,
  HotspotTemperature,
  MemoryTemperature,     // GDDR, or HBM (the hottest stack on the 13.0.6 class and 15.0.8)
  VrGfxTemperature,
  VrSocTemperature,      // on the 13.0.6 class and 15.0.8: the hottest of all voltage regulators
  VrMemTemperature,
  FanRpm,
  FanPwm,                // 0 .. 255
  Count,
};
inline constexpr uint32_t kMetricsSensorCount = static_cast<uint32_t>(MetricsSensor::Count);

// The layout the firmware fills.
enum class MetricsLayout : uint8_t {
  None,              // the back end has no metrics table in the companions (MP1 15.0.0, see the status file)
  Single,            // the one layout of the back end's SMU_METRICS structure
  Navi10Legacy, Navi10, Navi12Legacy, Navi12,
  SiennaV1, SiennaV2, SiennaV3,
  VangoghLegacy, Vangogh,
  Smu13_0_6V0, Smu13_0_6V1, Smu13_0_6V2, Smu13_0_12Static,
};
const char* metrics_layout_name(MetricsLayout layout);

struct MetricsSource {
  swsmu::Backend backend = swsmu::Backend::Count;
  IpVersion mp1;                  // the MP1 IP version (it separates the chips that share a back end)
  uint32_t firmware_version = 0;  // GetSmuVersion
  uint32_t driver_if_version = 0; // GetDriverIfVersion (Van Gogh's legacy layout)
  bool apu = false;               // the 13.0.6-class APU
  uint64_t umc_active_mask = 0;   // 15.0.8: active UMC channels, four per HBM stack
};

// The layout of `source`. False: the MP1 version is not one the back end serves.
[[nodiscard]] bool select_metrics_layout(const MetricsSource& source, MetricsLayout* out);

class AmdFwMetricsReader {
 public:
  // Selects the layout and resolves the field of every sensor the back end reports. False: an unknown back end or MP1 version, or a
  // field missing from the generated layouts (a companion that no longer matches).
  [[nodiscard]] bool init(const MetricsSource& source);

  bool ready() const { return ready_; }
  swsmu::Backend backend() const { return backend_; }
  MetricsLayout layout() const { return layout_; }
  // The bytes the metrics copy must hold (the layout's size).
  uint32_t bytes() const { return bytes_; }
  bool reports(MetricsSensor sensor) const;

  // One reading from a metrics copy (SmuMetricsCache). NotSupported: the back end does not report it (or, for HBM on 15.0.8, no stack is
  // active); InvalidArgument: not initialised, or `metrics` shorter than bytes().
  [[nodiscard]] SmuStatus read(ConstByteView metrics, MetricsSensor sensor, uint32_t* value) const;

 private:
  enum class Unit : uint8_t { None, Degrees, CentiDegrees, Q10Degrees, Rpm, Percent, HbmStacks };
  struct Slot {
    SmuField field;
    Unit unit = Unit::None;
  };
  [[nodiscard]] bool resolve(StringView header, StringView layout, StringView prefix, StringView field, Unit unit, Slot* out);

  Slot slots_[kMetricsSensorCount];
  MetricsLayout layout_ = MetricsLayout::None;
  swsmu::Backend backend_ = swsmu::Backend::Count;
  uint32_t bytes_ = 0;
  uint64_t umc_active_mask_ = 0;
  bool ready_ = false;
};

// Unit conversions (exposed for the tests). Q10: integer part * 1000 + (fraction * 1000) >> 10.
constexpr uint32_t q10_to_millidegrees(uint32_t q10) { return (q10 >> 10) * 1000u + (((q10 & 0x3FFu) * 1000u) >> 10); }
// PWM in percent to 0 .. 255, saturated.
constexpr uint32_t percent_to_pwm(uint32_t percent) { return percent >= 100 ? 255u : percent * 255u / 100u; }

}  // namespace hardware::amd_fw
