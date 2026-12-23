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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::amd_fw {

using swsmu::Backend;

const char* metrics_layout_name(MetricsLayout layout) {
  switch (layout) {
    case MetricsLayout::None: return "none";
    case MetricsLayout::Single: return "single";
    case MetricsLayout::Navi10Legacy: return "navi10-legacy";
    case MetricsLayout::Navi10: return "navi10";
    case MetricsLayout::Navi12Legacy: return "navi12-legacy";
    case MetricsLayout::Navi12: return "navi12";
    case MetricsLayout::SiennaV1: return "sienna-v1";
    case MetricsLayout::SiennaV2: return "sienna-v2";
    case MetricsLayout::SiennaV3: return "sienna-v3";
    case MetricsLayout::VangoghLegacy: return "vangogh-legacy";
    case MetricsLayout::Vangogh: return "vangogh";
    case MetricsLayout::Smu13_0_6V0: return "13.0.6-v0";
    case MetricsLayout::Smu13_0_6V1: return "13.0.6-v1";
    case MetricsLayout::Smu13_0_6V2: return "13.0.6-v2";
    case MetricsLayout::Smu13_0_12Static: return "13.0.12-static";
  }
  return "?";
}

bool select_metrics_layout(const MetricsSource& s, MetricsLayout* out) {
  const uint32_t fw = s.firmware_version;
  const IpVersion v = s.mp1;
  MetricsLayout layout = MetricsLayout::Single;
  switch (s.backend) {
    case Backend::Navi10:
      // Navi 12 (11.0.9) moved to the current layout after firmware 0x00341C00, Navi 14 (11.0.5) after 0x00351F00, Navi 10 (11.0.0) after
      // 0x002A3B00.
      if (v.is(11, 0, 9)) {
        layout = fw > 0x00341C00 ? MetricsLayout::Navi12 : MetricsLayout::Navi12Legacy;
      } else if (v.is(11, 0, 5)) {
        layout = fw > 0x00351F00 ? MetricsLayout::Navi10 : MetricsLayout::Navi10Legacy;
      } else if (v.is(11, 0, 0)) {
        layout = fw > 0x002A3B00 ? MetricsLayout::Navi10 : MetricsLayout::Navi10Legacy;
      } else [[unlikely]] {
        return false;
      }
      break;
    case Backend::SiennaCichlid:
      if (v.is(11, 0, 7)) {
        layout = fw >= 0x3A4900 ? MetricsLayout::SiennaV3 : fw >= 0x3A4300 ? MetricsLayout::SiennaV2 : MetricsLayout::SiennaV1;
      } else if (v.is(11, 0, 11)) {
        layout = fw >= 0x412D00 ? MetricsLayout::SiennaV2 : MetricsLayout::SiennaV1;
      } else if (v.is(11, 0, 12)) {
        layout = fw >= 0x3B2300 ? MetricsLayout::SiennaV2 : MetricsLayout::SiennaV1;
      } else if (v.is(11, 0, 13)) {
        layout = fw >= 0x491100 ? MetricsLayout::SiennaV2 : MetricsLayout::SiennaV1;
      } else [[unlikely]] {
        return false;
      }
      break;
    case Backend::Vangogh:
      layout = s.driver_if_version < 3 ? MetricsLayout::VangoghLegacy : MetricsLayout::Vangogh;
      break;
    case Backend::Smu13_0_6:
      // 13.0.6 and 13.0.14: V1 on the APU up to firmware 0x4556900, V0 otherwise.
      layout = s.apu && fw <= 0x4556900 ? MetricsLayout::Smu13_0_6V1 : MetricsLayout::Smu13_0_6V0;
      break;
    case Backend::Smu13_0_12:
      // The static-metrics capability (firmware 0x00561E00 and later) switches to the 13.0.12 table; before it, the 13.0.6 V2 layout.
      layout = fw >= 0x00561E00 ? MetricsLayout::Smu13_0_12Static : MetricsLayout::Smu13_0_6V2;
      break;
    case Backend::Smu15_0_0:
      layout = MetricsLayout::None;
      break;
    case Backend::Count:
      return false;
    default:
      break;
  }
  *out = layout;
  return true;
}

namespace {

constexpr uint32_t kSensors = kMetricsSensorCount;

// The field of each sensor, in MetricsSensor order; nullptr: not reported. Names from the table companions.
struct FieldSet {
  const char* field[kSensors];
};
// Navi 1x (every variant) and the Sienna Cichlid class (every version): whole degrees, RPM.
constexpr FieldSet kNavi = {{"TemperatureEdge", "TemperatureHotspot", "TemperatureMem", "TemperatureVrGfx", "TemperatureVrSoc", nullptr,
                              "CurrFanSpeed", nullptr}};
// Arcturus and Aldebaran: HBM and the memory regulator; only Arcturus has a fan.
constexpr FieldSet kArcturus = {{"TemperatureEdge", "TemperatureHotspot", "TemperatureHBM", "TemperatureVrGfx", "TemperatureVrSoc",
                                  "TemperatureVrMem", "CurrFanSpeed", nullptr}};
constexpr FieldSet kAldebaran = {{"TemperatureEdge", "TemperatureHotspot", "TemperatureHBM", "TemperatureVrGfx", "TemperatureVrSoc",
                                   "TemperatureVrMem", nullptr, nullptr}};
// 13.0.0 / 13.0.7: AvgTemperature indexed by TEMP_e (EDGE 0, HOTSPOT 1, MEM 4, VR_GFX 5, VR_SOC 8; TablesSmu13 companion).
constexpr FieldSet kSmu13 = {{"AvgTemperature[0]", "AvgTemperature[1]", "AvgTemperature[4]", "AvgTemperature[5]", "AvgTemperature[8]",
                               nullptr, "AvgFanRpm", "AvgFanPwm"}};
// 14.0.2: TEMP_e EDGE 0, HOTSPOT 1, MEM 4, VR_GFX 5, VR_SOC 6 (TablesSmu14Smu15 companion).
constexpr FieldSet kSmu14 = {{"AvgTemperature[0]", "AvgTemperature[1]", "AvgTemperature[4]", "AvgTemperature[5]", "AvgTemperature[6]",
                               nullptr, "AvgFanRpm", "AvgFanPwm"}};
// The APUs: GfxTemperature is the edge reading, SocTemperature the hotspot, in hundredths of a degree.
constexpr FieldSet kApu = {{"GfxTemperature", "SocTemperature", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}};
// The 13.0.6 class (every version) and 15.0.8, Q10 degrees. 15.0.8 has no MaxHbmTemperature: its memory reading is the hottest active stack.
constexpr FieldSet kQ10 = {{nullptr, "MaxSocketTemperature", "MaxHbmTemperature", nullptr, "MaxVrTemperature", nullptr, nullptr, nullptr}};
constexpr FieldSet kSmu15_0_8 = {{nullptr, "MaxSocketTemperature", "HbmTemperature", nullptr, "MaxVrTemperature", nullptr, nullptr, nullptr}};

struct Plan {
  const FieldSet* fields = nullptr;
  const char* header = "";   // a named layout's header file, "" for the table's own structure
  const char* layout = "";
  const char* prefix = "";   // the member that holds the variant inside the table's structure
  uint8_t temperature = 0;   // 0 degrees, 1 hundredths, 2 Q10
  bool hbm_stacks = false;
};

bool plan_of(Backend backend, MetricsLayout layout, Plan* out) {
  Plan p;
  switch (layout) {
    case MetricsLayout::None: *out = p; return true;
    case MetricsLayout::Navi10Legacy: p.fields = &kNavi; p.prefix = "nv10_legacy_metrics."; break;
    case MetricsLayout::Navi10: p.fields = &kNavi; p.prefix = "nv10_metrics."; break;
    case MetricsLayout::Navi12Legacy: p.fields = &kNavi; p.prefix = "nv12_legacy_metrics."; break;
    case MetricsLayout::Navi12: p.fields = &kNavi; p.prefix = "nv12_metrics."; break;
    case MetricsLayout::SiennaV1: p.fields = &kNavi; p.prefix = "SmuMetrics."; break;
    case MetricsLayout::SiennaV2: p.fields = &kNavi; p.prefix = "SmuMetrics_V2."; break;
    case MetricsLayout::SiennaV3: p.fields = &kNavi; p.prefix = "SmuMetrics_V3."; break;
    case MetricsLayout::VangoghLegacy:
      p.fields = &kApu; p.header = "smu11_driver_if_vangogh.h"; p.layout = "SmuMetrics_legacy_t"; p.temperature = 1; break;
    case MetricsLayout::Vangogh: p.fields = &kApu; p.prefix = "Current."; p.temperature = 1; break;
    case MetricsLayout::Smu13_0_6V0: p.fields = &kQ10; p.header = "smu_v13_0_6_pmfw.h"; p.layout = "MetricsTableV0_t"; p.temperature = 2; break;
    case MetricsLayout::Smu13_0_6V1: p.fields = &kQ10; p.header = "smu_v13_0_6_pmfw.h"; p.layout = "MetricsTableV1_t"; p.temperature = 2; break;
    case MetricsLayout::Smu13_0_6V2: p.fields = &kQ10; p.header = "smu_v13_0_6_pmfw.h"; p.layout = "MetricsTableV2_t"; p.temperature = 2; break;
    case MetricsLayout::Smu13_0_12Static:
      p.fields = &kQ10; p.header = "smu_v13_0_12_pmfw.h"; p.layout = "MetricsTable_t"; p.temperature = 2; break;
    case MetricsLayout::Single:
      switch (backend) {
        case Backend::Arcturus: p.fields = &kArcturus; break;
        case Backend::Aldebaran: p.fields = &kAldebaran; break;
        case Backend::Smu13_0_0: case Backend::Smu13_0_7: p.fields = &kSmu13; p.prefix = "SmuMetrics."; break;
        case Backend::Smu14_0_2: p.fields = &kSmu14; p.prefix = "SmuMetrics."; break;
        case Backend::CyanSkillfish: p.fields = &kApu; p.prefix = "Current."; p.temperature = 1; break;
        case Backend::Renoir: case Backend::YellowCarp: case Backend::Smu13_0_4: case Backend::Smu13_0_5: case Backend::Smu14_0_0:
          p.fields = &kApu; p.temperature = 1; break;
        case Backend::Smu15_0_8:
          p.fields = &kSmu15_0_8; p.header = "smu_v15_0_8_pmfw.h"; p.layout = "MetricsTable_t"; p.temperature = 2; p.hbm_stacks = true; break;
        default: return false;   // a back end with variants never takes Single
      }
      break;
  }
  *out = p;
  return true;
}

}  // namespace

bool AmdFwMetricsReader::resolve(StringView header, StringView layout, StringView prefix, StringView field, Unit unit, Slot* out) {
  FixedString<96> path;
  if (!path.assign(prefix) || !path.append(field)) [[unlikely]] return false;
  SmuField f;
  const bool found = layout.empty() ? swsmu_table_field(backend_, swsmu::Table::SmuMetrics, path, &f)
                                    : swsmu_layout_field(header, layout, path, &f);
  if (!found) [[unlikely]] return false;
  // Every reading is an unsigned field of at most 32 bits; whole and hundredths of degrees are 16-bit (so * 1000 cannot overflow).
  const bool is_unsigned = f.kind == SmuFieldKind::U8 || f.kind == SmuFieldKind::U16 || f.kind == SmuFieldKind::U32;
  const bool narrow = unit != Unit::Degrees && unit != Unit::CentiDegrees ? true : f.element_bytes <= 2;
  if (!is_unsigned || !narrow) [[unlikely]] return false;
  out->field = f;
  out->unit = unit;
  return true;
}

bool AmdFwMetricsReader::init(const MetricsSource& source) {
  ready_ = false;
  for (Slot& s : slots_) s = Slot{};
  MetricsLayout layout;
  if (!select_metrics_layout(source, &layout)) [[unlikely]] return false;
  Plan plan;
  if (!plan_of(source.backend, layout, &plan)) [[unlikely]] return false;
  backend_ = source.backend;
  layout_ = layout;
  umc_active_mask_ = source.umc_active_mask;
  bytes_ = 0;
  if (plan.fields) {
    const StringView layout_name(plan.layout);
    if (layout_name.empty()) {
      SmuTableInfo info;
      if (!swsmu_table(backend_, swsmu::Table::SmuMetrics, &info) || info.size != SmuTableSize::Fixed) [[unlikely]] return false;
      bytes_ = info.bytes;
    } else if (!swsmu_layout_bytes(plan.header, layout_name, &bytes_)) [[unlikely]] {
      return false;
    }
    constexpr Unit kTemperatureUnits[3] = {Unit::Degrees, Unit::CentiDegrees, Unit::Q10Degrees};
    for (uint32_t i = 0; i < kSensors; ++i) {
      const char* name = plan.fields->field[i];
      if (!name) continue;
      Unit unit = kTemperatureUnits[plan.temperature];
      if (i == static_cast<uint32_t>(MetricsSensor::FanRpm)) unit = Unit::Rpm;
      if (i == static_cast<uint32_t>(MetricsSensor::FanPwm)) unit = Unit::Percent;
      if (plan.hbm_stacks && i == static_cast<uint32_t>(MetricsSensor::MemoryTemperature)) unit = Unit::HbmStacks;
      if (!resolve(plan.header, layout_name, plan.prefix, name, unit, &slots_[i])) [[unlikely]] return false;
    }
  }
  ready_ = true;
  return true;
}

bool AmdFwMetricsReader::reports(MetricsSensor sensor) const {
  const uint32_t i = static_cast<uint32_t>(sensor);
  return ready_ && i < kSensors && slots_[i].unit != Unit::None;
}

SmuStatus AmdFwMetricsReader::read(ConstByteView metrics, MetricsSensor sensor, uint32_t* value) const {
  const uint32_t i = static_cast<uint32_t>(sensor);
  if (!ready_ || i >= kSensors) [[unlikely]] return SmuStatus::InvalidArgument;
  if (metrics.size() < bytes_) [[unlikely]] return SmuStatus::InvalidArgument;
  const Slot& slot = slots_[i];
  if (slot.unit == Unit::None) return SmuStatus::NotSupported;
  if (slot.unit == Unit::HbmStacks) {
    // The hottest HBM stack whose four UMC channels are all active (15.0.8). The field is the first element of the per-stack array.
    uint32_t hottest = 0;
    bool any = false;
    SmuField element = slot.field;
    element.elements = 1;
    for (uint32_t stack = 0; stack < slot.field.elements && stack < 16; ++stack) {
      if (((umc_active_mask_ >> (4 * stack)) & 0xF) != 0xF) continue;
      int64_t raw = 0;
      element.offset = slot.field.offset + stack * slot.field.element_bytes;
      if (!read_field(metrics, element, &raw)) [[unlikely]] return SmuStatus::InvalidArgument;
      const uint32_t t = static_cast<uint32_t>(raw);
      hottest = t > hottest ? t : hottest;
      any = true;
    }
    if (!any) return SmuStatus::NotSupported;
    *value = q10_to_millidegrees(hottest);
    return SmuStatus::Ok;
  }
  int64_t raw = 0;
  if (!read_field(metrics, slot.field, &raw)) [[unlikely]] return SmuStatus::InvalidArgument;
  const uint32_t r = static_cast<uint32_t>(raw);   // every metrics field read here is unsigned and at most 32 bits wide
  switch (slot.unit) {
    case Unit::Degrees: *value = r * 1000u; break;          // u16 fields: no overflow
    case Unit::CentiDegrees: *value = r * 10u; break;
    case Unit::Q10Degrees: *value = q10_to_millidegrees(r); break;
    case Unit::Rpm: *value = r; break;
    case Unit::Percent: *value = percent_to_pwm(r); break;
    case Unit::None: case Unit::HbmStacks: return SmuStatus::NotSupported;
  }
  return SmuStatus::Ok;
}

}  // namespace hardware::amd_fw
