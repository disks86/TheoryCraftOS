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

// The table-based power controls of docs/Hardware/AMD/FirmwarePspSmu.md sections 15.3.1 and 15.7, over the generated table layouts:
//   - set_custom_profile(): the activity-monitor coefficients of the custom workload (read the table, write the user's values per clock,
//     write it back, SetWorkloadMask with the custom bit) for Navi 1x, the Sienna Cichlid class, Arcturus, 13.0.0, 13.0.7 and 14.0.2;
//   - AmdFwOverdrive: the overdrive table of Navi 1x and the Sienna Cichlid class ("classic": edits checked against the VBIOS overdrive
//     limits the caller passes, upload only when the table changed) and of 13.0.0, 13.0.7 and 14.0.2 (FeatureCtrlMask: limits and offered
//     features from the PPTable, the commit mask rule, the boot-copy comparison, resume);
//   - pptable_thermal_limits(): the edge, hotspot and memory limits of the PPTable (15.7): its TemperatureLimit array or named limits.
// Every table field is reached by its header name through swsmu_table_field(), so no offset is typed here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_fw {

// ------------------------------------------------------------------------------------------------------------------------------------------ custom profile

// The activity-monitor layout of a back end (the table of 15.3.1): `clocks` clock prefixes, each followed in the user's input by a "given"
// flag and `fields` values, in the order of `field_names`.
struct ActivityMonitorLayout {
  uint8_t clocks = 0;
  uint8_t fields = 0;
  const char* clock_names[3] = {};
  const char* field_names[9] = {};
  constexpr uint32_t values_per_clock() const { return 1u + fields; }
  constexpr uint32_t input_values() const { return uint32_t{clocks} * values_per_clock(); }
};
// False: the back end has no custom-coefficient layout in the document.
[[nodiscard]] bool activity_monitor_layout(swsmu::Backend backend, ActivityMonitorLayout* out);

// 15.3.1 "Custom profile coefficients". `input` holds, for every clock of the layout in order, the "given" flag (0 = leave that clock's
// fields alone) and the field values. `profiles` is the OR of workload_bit() of the other profiles to keep active; the custom bit is added.
// Errors: NotSupported (no layout, no table, Arcturus firmware < 0x360D00), InvalidArgument (input of the wrong length, a value outside its
// field's type, a driver table smaller than the table), or the status of the transfer or message that failed. Nothing is written back when
// a value is refused.
[[nodiscard]] SmuStatus set_custom_profile(AmdFwSmuControl& control, IAmdFwDevice& device, ByteView driver_table,
                                           ArrayView<const int64_t> input, uint32_t profiles);

// ------------------------------------------------------------------------------------------------------------------------------------------ overdrive

enum class OverdriveKind : uint8_t {
  None,          // the back end has no overdrive table (APUs use AmdFwSmuControl's commits)
  Classic,       // Navi 1x, Sienna Cichlid class
  FeatureMask,   // 13.0.0, 13.0.7, 14.0.2
};
OverdriveKind overdrive_kind(swsmu::Backend backend);

// The PP_OD_FEATURE_* bits of 15.3.1 (13.0.0/13.0.7) and of the 14.0.2 header (table companion).
namespace od13 {
inline constexpr uint8_t kGfxVfCurve = 0, kPpt = 2, kFanCurve = 3, kGfxclk = 7, kUclk = 8, kZeroFan = 9, kTemperature = 10;
}
namespace od14 {
inline constexpr uint8_t kGfxVfCurve = 0, kGfxVmax = 1, kSocVmax = 2, kPpt = 3, kFanCurve = 4, kFanLegacy = 5, kFullCtrl = 6, kTdc = 7,
                         kGfxclk = 8, kUclk = 9, kFclk = 10, kZeroFan = 11, kTemperature = 12, kEdc = 13;
}

// A limit of the classic overdrive, from the VBIOS power-play table's overdrive settings (AtomBios / the family unit): the field of
// OverDriveTable_t by its header name and its inclusive range. A field with no limit is not offered. Voltages (GfxclkVolt1..3) in mV.
struct OdLimit {
  const char* field = nullptr;
  int32_t min = 0, max = 0;
};

class AmdFwOverdrive {
 public:
  // The largest OverDriveTable_t of the companions is 156 bytes (14.0.2).
  static constexpr uint32_t kMaxTableBytes = 160;

  // `driver_table` is the 6.8 driver table (at least the overdrive table's size).
  AmdFwOverdrive(AmdFwSmuControl& control, IAmdFwDevice& device, ByteView driver_table);
  AmdFwOverdrive(const AmdFwOverdrive&) = delete;
  AmdFwOverdrive& operator=(const AmdFwOverdrive&) = delete;

  // At init (not on resume): reads TABLE_OVERDRIVE into the boot and the user copies (FeatureMask: with FeatureCtrlMask cleared in both),
  // and takes the limits: FeatureMask from `pptable` (SkuTable.OverDriveLimitsMin or ...BasicMin, and ...BasicMax with the offered
  // features in its FeatureCtrlMask; the fan curve also needs non-zero temperature and PWM limits), Classic from `classic_limits`.
  [[nodiscard]] SmuStatus init(ConstByteView pptable, ArrayView<const OdLimit> classic_limits);

  OverdriveKind kind() const { return kind_; }
  bool ready() const { return ready_; }
  // FeatureMask: the features offered (bit set in OverDriveLimitsBasicMax.FeatureCtrlMask, fan curve rule applied).
  uint32_t offered_features() const { return offered_; }
  // The FeatureCtrlMask of the last upload (FeatureMask), and the bits of the edits since then.
  uint32_t committed_mask() const { return committed_; }
  uint32_t pending_mask() const { return pending_; }

  // Edits element `index` of the field `field` of the user copy (index 0 for a scalar). The field must be one the document lets the user
  // edit on this back end, its feature offered (FeatureMask) or its limit given (Classic), the value inside the limits and the field's
  // type. Classic voltages (GfxclkVolt1..3) are given in mV and stored as mV x 4; a voltage of 0 asks the firmware for the default with
  // GetVoltageByDpm((PPCLK_GFXCLK << 16) | MHz of the matching GfxclkFreq point). Sienna Cichlid class VddGfxOffset needs SMU firmware
  // >= 0x003A2900 on MP1 11.0.7.
  // Errors: NotSupported (unknown field, feature not offered, no limit, firmware too old), InvalidArgument (index, range), the status of
  // GetVoltageByDpm.
  [[nodiscard]] SmuStatus set(StringView field, uint32_t index, int64_t value);
  // The user copy's element (Classic voltages in the stored unit, mV x 4).
  [[nodiscard]] SmuStatus get(StringView field, uint32_t index, int64_t* value) const;
  [[nodiscard]] SmuStatus boot_value(StringView field, uint32_t index, int64_t* value) const;

  // Classic: uploads the user copy with TransferTableDram2Smu when it differs from what was last sent. FeatureMask: the mask rule of
  // 15.3.1 step 3, upload when the bytes from VoltageOffsetPerZoneBoundary to the end or the mask changed, then FeatureCtrlMask cleared
  // in both local copies. `uploaded` says whether a transfer was made.
  [[nodiscard]] SmuStatus commit(bool* uploaded);
  // After resume: uploads the user copy again (FeatureMask: with the committed mask, cleared again afterwards).
  [[nodiscard]] SmuStatus resume();

 // The editable fields of a back end (defined in the .cpp).
  struct Descriptor;

 private:
  [[nodiscard]] const Descriptor* descriptor(StringView field, uint32_t* index) const;
  [[nodiscard]] bool table_field(StringView field, SmuField* out) const;
  [[nodiscard]] bool limit_field(bool maximum, StringView field, SmuField* out) const;
  [[nodiscard]] SmuStatus element(const SmuField& whole, uint32_t index, SmuField* out) const;
  [[nodiscard]] SmuStatus check_limits(const Descriptor& d, StringView field, uint32_t index, int64_t value) const;
  [[nodiscard]] SmuStatus default_voltage(const Descriptor& d, int64_t* stored);
  [[nodiscard]] SmuStatus upload(ConstByteView table);
  [[nodiscard]] bool write_mask(ByteView table, uint32_t mask) const;
  [[nodiscard]] bool fields_equal_boot(uint8_t bit) const;
  ByteView user() { return ByteView(user_, table_bytes_); }
  ConstByteView user() const { return ConstByteView(user_, table_bytes_); }
  ConstByteView boot() const { return ConstByteView(boot_, table_bytes_); }
  ConstByteView sent() const { return ConstByteView(sent_, table_bytes_); }

  AmdFwSmuControl& control_;
  IAmdFwDevice& device_;
  ByteView driver_table_;
  swsmu::Backend backend_;
  OverdriveKind kind_;
  uint32_t table_bytes_ = 0;
  uint32_t compare_from_ = 0;   // FeatureMask: offset of VoltageOffsetPerZoneBoundary
  uint32_t offered_ = 0, committed_ = 0, pending_ = 0;
  bool ready_ = false;
  // FeatureMask limits: the PPTable's OverDriveLimits structures, copied (at most 96 bytes each).
  uint8_t limit_min_[128] = {};
  uint8_t limit_max_[128] = {};
  uint32_t limit_bytes_ = 0;
  uint32_t limit_min_offset_ = 0, limit_max_offset_ = 0;
  // Classic limits, by descriptor index (a field without a limit is not offered).
  static constexpr uint32_t kMaxDescriptors = 32;
  int32_t classic_min_[kMaxDescriptors] = {};
  int32_t classic_max_[kMaxDescriptors] = {};
  uint32_t classic_limited_ = 0;   // bit per descriptor
  uint8_t boot_[kMaxTableBytes] = {};
  uint8_t user_[kMaxTableBytes] = {};
  uint8_t sent_[kMaxTableBytes] = {};
};

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.7

// The PPTable's edge, hotspot and memory limits (degrees C): the TemperatureLimit entries TEMP_EDGE, TEMP_HOTSPOT and TEMP_MEM of the back
// end's TEMP_e (13.0.0, 13.0.7, 14.0.2, Sienna Cichlid class), or TedgeLimit / ThotspotLimit / TmemLimit (Navi 1x, Arcturus; Aldebaran has
// no edge limit and reports 0).
struct PptableThermalLimits {
  int32_t edge_c = 0, hotspot_c = 0, memory_c = 0;
};
// NotSupported: the back end has no PPTable layout in the companions (the APUs, 13.0.6 class, 15.0.x); InvalidArgument: `pptable`
// shorter than the fields.
[[nodiscard]] SmuStatus pptable_thermal_limits(swsmu::Backend backend, ConstByteView pptable, PptableThermalLimits* out);

}  // namespace hardware::amd_fw
