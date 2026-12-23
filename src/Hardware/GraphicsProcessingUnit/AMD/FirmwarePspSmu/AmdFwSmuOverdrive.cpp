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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuOverdrive.hpp"

namespace hardware::amd_fw {

using swsmu::Backend;
using swsmu::Message;
using swsmu::Table;

namespace {

// A field path "<prefix><name>" (the prefix is the wrapper structure of an External table, or empty), looked up in the generated layouts.
[[nodiscard]] bool lookup(Backend backend, Table table, StringView prefix, StringView name, SmuField* out) {
  char path[128];
  const ArrayView<char> buffer(path, sizeof(path));
  if (name.size() > sizeof(path) - prefix.size()) [[unlikely]] return false;
  ArrayView<char> head, tail;
  if (!buffer.try_subview(0, prefix.size(), &head) || !buffer.try_subview(prefix.size(), name.size(), &tail)) [[unlikely]] return false;
  if (!head.copy_from(ArrayView<const char>(prefix.data(), prefix.size())) || !tail.copy_from(ArrayView<const char>(name.data(), name.size())))
      [[unlikely]] {
    return false;
  }
  return swsmu_table_field(backend, table, StringView(path, prefix.size() + name.size()), out);
}

// The field in the table itself or in its External wrapper.
[[nodiscard]] bool lookup_wrapped(Backend backend, Table table, StringView wrapper, StringView name, SmuField* out) {
  return lookup(backend, table, wrapper, name, out) || lookup(backend, table, StringView(), name, out);
}

// The element `index` of a whole field (a scalar has one element).
[[nodiscard]] bool element_of(const SmuField& whole, uint32_t index, SmuField* out) {
  if (index >= whole.elements) [[unlikely]] return false;
  *out = whole;
  out->offset = whole.offset + index * whole.element_bytes;
  out->elements = 1;
  return true;
}

// The bytes of a whole field (every element).
[[nodiscard]] bool field_bytes(ConstByteView table, const SmuField& whole, ConstByteView* out) {
  return table.try_subview(whole.offset, uint64_t{whole.element_bytes} * whole.elements, out);
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------ custom profile

bool activity_monitor_layout(Backend backend, ActivityMonitorLayout* out) {
  // 15.3.1, "Custom profile coefficients" table.
  static constexpr ActivityMonitorLayout kNavi10 = {
      3, 9, {"Gfx", "Soc", "Mem"},
      {"FPS", "MinFreqStep", "MinActiveFreqType", "MinActiveFreq", "BoosterFreqType", "BoosterFreq", "PD_Data_limit_c", "PD_Data_error_coeff",
       "PD_Data_error_rate_coeff"}};
  static constexpr ActivityMonitorLayout kSienna = {
      3, 9, {"Gfx", "Fclk", "Mem"},
      {"FPS", "MinFreqStep", "MinActiveFreqType", "MinActiveFreq", "BoosterFreqType", "BoosterFreq", "PD_Data_limit_c", "PD_Data_error_coeff",
       "PD_Data_error_rate_coeff"}};
  static constexpr ActivityMonitorLayout kArcturus = {
      2, 9, {"Gfx", "Mem"},
      {"FPS", "UseRlcBusy", "MinActiveFreqType", "MinActiveFreq", "BoosterFreqType", "BoosterFreq", "PD_Data_limit_c", "PD_Data_error_coeff",
       "PD_Data_error_rate_coeff"}};
  static constexpr ActivityMonitorLayout kSmu13 = {
      2, 8, {"Gfx", "Fclk"},
      {"FPS", "MinActiveFreqType", "MinActiveFreq", "BoosterFreqType", "BoosterFreq", "PD_Data_limit_c", "PD_Data_error_coeff",
       "PD_Data_error_rate_coeff"}};
  static constexpr ActivityMonitorLayout kSmu13_0_7 = {
      2, 7, {"Gfx", "Fclk"}, {"ActiveHystLimit", "IdleHystLimit", "FPS", "MinActiveFreqType", "BoosterFreqType", "MinActiveFreq", "BoosterFreq"}};
  switch (backend) {
    case Backend::Navi10: *out = kNavi10; return true;
    case Backend::SiennaCichlid: *out = kSienna; return true;
    case Backend::Arcturus: *out = kArcturus; return true;
    case Backend::Smu13_0_0: case Backend::Smu14_0_2: *out = kSmu13; return true;
    case Backend::Smu13_0_7: *out = kSmu13_0_7; return true;
    default: return false;
  }
}

namespace {

inline constexpr uint32_t kMaxActivityMonitorBytes = 160;   // the largest DpmActivityMonitorCoeffInt(External)_t is 140 bytes (14.0.2)

// Writes the given clocks' values of `input` into `table`. False: a field the layout names is missing, or a value outside its type.
[[nodiscard]] bool write_coefficients(Backend backend, const ActivityMonitorLayout& layout, ArrayView<const int64_t> input, ByteView table) {
  for (uint32_t c = 0; c < layout.clocks; ++c) {
    const uint32_t base = c * layout.values_per_clock();
    if (input[base] == 0) continue;   // this clock's parameters are not given
    const StringView clock(layout.clock_names[c]);
    for (uint32_t f = 0; f < layout.fields; ++f) {
      const StringView field(layout.field_names[f]);
      char name[64];
      const ArrayView<char> buffer(name, sizeof(name));
      ArrayView<char> a, b, d;
      if (clock.size() + 1 + field.size() > sizeof(name)) [[unlikely]] return false;
      if (!buffer.try_subview(0, clock.size(), &a) || !buffer.try_subview(clock.size(), 1, &b) ||
          !buffer.try_subview(clock.size() + 1, field.size(), &d)) [[unlikely]] {
        return false;
      }
      if (!a.copy_from(ArrayView<const char>(clock.data(), clock.size())) || !d.copy_from(ArrayView<const char>(field.data(), field.size())))
          [[unlikely]] {
        return false;
      }
      b[0] = '_';
      SmuField at;
      if (!lookup_wrapped(backend, Table::ActivityMonitorCoeff, "DpmActivityMonitorCoeffInt.",
                          StringView(name, clock.size() + 1 + field.size()), &at)) [[unlikely]] {
        return false;
      }
      if (!write_field(table, at, input[base + 1 + f])) [[unlikely]] return false;
    }
  }
  return true;
}

}  // namespace

SmuStatus set_custom_profile(AmdFwSmuControl& control, IAmdFwDevice& device, ByteView driver_table, ArrayView<const int64_t> input,
                             uint32_t profiles) {
  const Backend backend = control.backend();
  ActivityMonitorLayout layout;
  if (!activity_monitor_layout(backend, &layout)) [[unlikely]] return SmuStatus::NotSupported;
  if (input.size() != layout.input_values()) [[unlikely]] return SmuStatus::InvalidArgument;
  // Arcturus refuses the custom profile on SMU firmware < 0x360D00 (15.3.1): refuse before touching the table.
  if (backend == Backend::Arcturus && control.smu_version() < 0x360D00) [[unlikely]] return SmuStatus::NotSupported;
  const uint8_t custom_bit = control.mailbox().map().workloads[static_cast<uint32_t>(swsmu::Workload::Custom)];
  if (custom_bit == 0xFF) [[unlikely]] return SmuStatus::NotSupported;
  SmuTableInfo info;
  if (!swsmu_table(backend, Table::ActivityMonitorCoeff, &info) || info.size != SmuTableSize::Fixed) [[unlikely]] {
    return SmuStatus::NotSupported;
  }
  if (info.bytes > kMaxActivityMonitorBytes || driver_table.size() < info.bytes) [[unlikely]] return SmuStatus::InvalidArgument;

  // Every value is checked against its field before any transfer, so a refused input leaves the firmware's table alone.
  uint8_t scratch[kMaxActivityMonitorBytes] = {};
  if (!write_coefficients(backend, layout, input, ByteView(scratch, info.bytes))) [[unlikely]] return SmuStatus::InvalidArgument;

  // Step 1: read the custom workload's table; 2: write the values; 3: write it back; 4: SetWorkloadMask with the custom bit.
  uint8_t table[kMaxActivityMonitorBytes] = {};
  const ByteView local(table, info.bytes);
  SmuStatus status = control.mailbox().table_from_smu(device, driver_table, Table::ActivityMonitorCoeff, custom_bit, local);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!write_coefficients(backend, layout, input, local)) [[unlikely]] return SmuStatus::InvalidArgument;
  status = control.mailbox().table_to_smu(device, driver_table, Table::ActivityMonitorCoeff, custom_bit, local);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return control.set_workloads(profiles | workload_bit(swsmu::Workload::Custom));
}

// ------------------------------------------------------------------------------------------------------------------------------------------ overdrive

OverdriveKind overdrive_kind(Backend backend) {
  switch (backend) {
    case Backend::Navi10: case Backend::SiennaCichlid: return OverdriveKind::Classic;
    case Backend::Smu13_0_0: case Backend::Smu13_0_7: case Backend::Smu14_0_2: return OverdriveKind::FeatureMask;
    default: return OverdriveKind::None;
  }
}

// How a feature's bit is kept at commit (15.3.1 step 3).
enum class OdRule : uint8_t {
  CompareBoot,   // cleared when every field of the feature equals the boot copy
  PptZero,       // cleared when the field is 0
  Keep,          // the document names no clearing rule: the bit stays once an edit set it
};
enum class OdSpecial : uint8_t { None, Voltage /* classic mV x 4, default by GetVoltageByDpm */, VddGfxOffset /* firmware gate on 11.0.7 */ };

struct AmdFwOverdrive::Descriptor {
  const char* name;
  uint8_t bit;          // FeatureMask: the feature's bit; Classic: unused
  OdRule rule;
  OdSpecial special;
  const char* pair;     // Voltage: the frequency field of the same curve point
};

namespace {

constexpr OdRule kC = OdRule::CompareBoot, kK = OdRule::Keep;
constexpr OdSpecial kN = OdSpecial::None;

// The descriptor tables. The fan fields of FAN_CURVE and ZERO_FAN follow the table companions' OverDriveTable_t; MaxOpTemp belongs to
// TEMPERATURE (decision recorded in the status file).
constexpr AmdFwOverdrive::Descriptor kNavi10[] = {
    {"GfxclkFmin", 0, kK, kN, nullptr}, {"GfxclkFmax", 0, kK, kN, nullptr}, {"UclkFmax", 0, kK, kN, nullptr},
    {"GfxclkFreq1", 0, kK, kN, nullptr}, {"GfxclkFreq2", 0, kK, kN, nullptr}, {"GfxclkFreq3", 0, kK, kN, nullptr},
    {"GfxclkVolt1", 0, kK, OdSpecial::Voltage, "GfxclkFreq1"}, {"GfxclkVolt2", 0, kK, OdSpecial::Voltage, "GfxclkFreq2"},
    {"GfxclkVolt3", 0, kK, OdSpecial::Voltage, "GfxclkFreq3"},
};
constexpr AmdFwOverdrive::Descriptor kSienna[] = {
    {"GfxclkFmin", 0, kK, kN, nullptr}, {"GfxclkFmax", 0, kK, kN, nullptr}, {"UclkFmin", 0, kK, kN, nullptr},
    {"UclkFmax", 0, kK, kN, nullptr}, {"VddGfxOffset", 0, kK, OdSpecial::VddGfxOffset, nullptr},
};
constexpr AmdFwOverdrive::Descriptor kSmu13[] = {
    {"VoltageOffsetPerZoneBoundary", od13::kGfxVfCurve, kC, kN, nullptr},
    {"GfxclkFmin", od13::kGfxclk, kC, kN, nullptr}, {"GfxclkFmax", od13::kGfxclk, kC, kN, nullptr},
    {"UclkFmin", od13::kUclk, kC, kN, nullptr}, {"UclkFmax", od13::kUclk, kC, kN, nullptr},
    {"Ppt", od13::kPpt, OdRule::PptZero, kN, nullptr},
    {"FanLinearPwmPoints", od13::kFanCurve, kC, kN, nullptr}, {"FanLinearTempPoints", od13::kFanCurve, kC, kN, nullptr},
    {"FanMinimumPwm", od13::kFanCurve, kC, kN, nullptr}, {"AcousticTargetRpmThreshold", od13::kFanCurve, kC, kN, nullptr},
    {"AcousticLimitRpmThreshold", od13::kFanCurve, kC, kN, nullptr}, {"FanTargetTemperature", od13::kFanCurve, kC, kN, nullptr},
    {"FanMode", od13::kFanCurve, kC, kN, nullptr},
    {"FanZeroRpmEnable", od13::kZeroFan, kC, kN, nullptr}, {"FanZeroRpmStopTemp", od13::kZeroFan, kC, kN, nullptr},
    {"MaxOpTemp", od13::kTemperature, kK, kN, nullptr},
};
constexpr AmdFwOverdrive::Descriptor kSmu14_0_2[] = {
    {"VoltageOffsetPerZoneBoundary", od14::kGfxVfCurve, kC, kN, nullptr},
    {"VddGfxVmax", od14::kGfxVmax, kK, kN, nullptr}, {"VddSocVmax", od14::kSocVmax, kK, kN, nullptr},
    {"GfxclkFoffset", od14::kGfxclk, kC, kN, nullptr},
    {"UclkFmin", od14::kUclk, kC, kN, nullptr}, {"UclkFmax", od14::kUclk, kC, kN, nullptr},
    {"FclkFmin", od14::kFclk, kK, kN, nullptr}, {"FclkFmax", od14::kFclk, kK, kN, nullptr},
    {"Ppt", od14::kPpt, OdRule::PptZero, kN, nullptr}, {"Tdc", od14::kTdc, kK, kN, nullptr},
    {"FanLinearPwmPoints", od14::kFanCurve, kC, kN, nullptr}, {"FanLinearTempPoints", od14::kFanCurve, kC, kN, nullptr},
    {"FanMinimumPwm", od14::kFanCurve, kC, kN, nullptr}, {"AcousticTargetRpmThreshold", od14::kFanCurve, kC, kN, nullptr},
    {"AcousticLimitRpmThreshold", od14::kFanCurve, kC, kN, nullptr}, {"FanTargetTemperature", od14::kFanCurve, kC, kN, nullptr},
    {"FanMode", od14::kFanCurve, kC, kN, nullptr},
    {"FanZeroRpmEnable", od14::kZeroFan, kC, kN, nullptr}, {"FanZeroRpmStopTemp", od14::kZeroFan, kC, kN, nullptr},
    {"MaxOpTemp", od14::kTemperature, kK, kN, nullptr},
    {"GfxVoltageFullCtrlMode", od14::kFullCtrl, kK, kN, nullptr}, {"SocVoltageFullCtrlMode", od14::kFullCtrl, kK, kN, nullptr},
    {"GfxclkFullCtrlMode", od14::kFullCtrl, kK, kN, nullptr}, {"UclkFullCtrlMode", od14::kFullCtrl, kK, kN, nullptr},
    {"FclkFullCtrlMode", od14::kFullCtrl, kK, kN, nullptr},
    {"GfxEdc", od14::kEdc, kK, kN, nullptr}, {"GfxPccLimitControl", od14::kEdc, kK, kN, nullptr},
};

ArrayView<const AmdFwOverdrive::Descriptor> descriptors_of(Backend backend) {
  switch (backend) {
    case Backend::Navi10: return ArrayView<const AmdFwOverdrive::Descriptor>(kNavi10, sizeof(kNavi10) / sizeof(kNavi10[0]));
    case Backend::SiennaCichlid: return ArrayView<const AmdFwOverdrive::Descriptor>(kSienna, sizeof(kSienna) / sizeof(kSienna[0]));
    case Backend::Smu13_0_0: case Backend::Smu13_0_7:
      return ArrayView<const AmdFwOverdrive::Descriptor>(kSmu13, sizeof(kSmu13) / sizeof(kSmu13[0]));
    case Backend::Smu14_0_2: return ArrayView<const AmdFwOverdrive::Descriptor>(kSmu14_0_2, sizeof(kSmu14_0_2) / sizeof(kSmu14_0_2[0]));
    default: return ArrayView<const AmdFwOverdrive::Descriptor>();
  }
}
static_assert(sizeof(kSmu14_0_2) / sizeof(kSmu14_0_2[0]) <= 32 && sizeof(kSmu13) / sizeof(kSmu13[0]) <= 32);

// 15.3.1 step 2: the PPTable's limit structures. 14.0.2 names its minimum OverDriveLimitsBasicMin.
StringView limits_min_path(Backend backend) {
  return backend == Backend::Smu14_0_2 ? StringView("SkuTable.OverDriveLimitsBasicMin") : StringView("SkuTable.OverDriveLimitsMin");
}
constexpr StringView kLimitsMaxPath = "SkuTable.OverDriveLimitsBasicMax";
constexpr StringView kOdWrapper = "OverDriveTable.";

}  // namespace

AmdFwOverdrive::AmdFwOverdrive(AmdFwSmuControl& control, IAmdFwDevice& device, ByteView driver_table)
    : control_(control), device_(device), driver_table_(driver_table), backend_(control.backend()), kind_(overdrive_kind(control.backend())) {}

const AmdFwOverdrive::Descriptor* AmdFwOverdrive::descriptor(StringView field, uint32_t* index) const {
  const ArrayView<const Descriptor> list = descriptors_of(backend_);
  for (uint32_t i = 0; i < list.size(); ++i) {
    if (StringView(list[i].name) == field) {
      *index = i;
      return &list[i];
    }
  }
  return nullptr;
}

bool AmdFwOverdrive::table_field(StringView field, SmuField* out) const {
  return lookup_wrapped(backend_, Table::Overdrive, kOdWrapper, field, out);
}

bool AmdFwOverdrive::limit_field(bool maximum, StringView field, SmuField* out) const {
  char prefix[48];
  const StringView base = maximum ? kLimitsMaxPath : limits_min_path(backend_);
  const ArrayView<char> buffer(prefix, sizeof(prefix));
  ArrayView<char> head;
  if (base.size() + 1 > sizeof(prefix) || !buffer.try_subview(0, base.size(), &head)) [[unlikely]] return false;
  if (!head.copy_from(ArrayView<const char>(base.data(), base.size()))) [[unlikely]] return false;
  buffer[base.size()] = '.';
  if (!lookup(backend_, Table::Pptable, StringView(prefix, base.size() + 1), field, out)) return false;
  const uint32_t start = maximum ? limit_max_offset_ : limit_min_offset_;
  if (out->offset < start) [[unlikely]] return false;
  out->offset -= start;   // relative to the copied structure
  return true;
}

SmuStatus AmdFwOverdrive::element(const SmuField& whole, uint32_t index, SmuField* out) const {
  return element_of(whole, index, out) ? SmuStatus::Ok : SmuStatus::InvalidArgument;
}

bool AmdFwOverdrive::write_mask(ByteView table, uint32_t mask) const {
  SmuField f;
  return table_field("FeatureCtrlMask", &f) && write_field(table, f, mask);
}

SmuStatus AmdFwOverdrive::init(ConstByteView pptable, ArrayView<const OdLimit> classic_limits) {
  ready_ = false;
  if (kind_ == OverdriveKind::None) [[unlikely]] return SmuStatus::NotSupported;
  SmuTableInfo info;
  if (!swsmu_table(backend_, Table::Overdrive, &info) || info.size != SmuTableSize::Fixed) [[unlikely]] return SmuStatus::NotSupported;
  if (info.bytes > kMaxTableBytes || driver_table_.size() < info.bytes) [[unlikely]] return SmuStatus::InvalidArgument;
  table_bytes_ = info.bytes;
  offered_ = committed_ = pending_ = 0;
  classic_limited_ = 0;

  if (kind_ == OverdriveKind::FeatureMask) {
    // Step 2: the limit structures of the PPTable, and the offered features.
    SmuField min_struct, max_struct;
    if (!swsmu_table_field(backend_, Table::Pptable, limits_min_path(backend_), &min_struct) ||
        !swsmu_table_field(backend_, Table::Pptable, kLimitsMaxPath, &max_struct)) [[unlikely]] {
      return SmuStatus::NotSupported;
    }
    const uint64_t bytes = uint64_t{min_struct.element_bytes} * min_struct.elements;
    if (bytes > sizeof(limit_min_) || bytes != uint64_t{max_struct.element_bytes} * max_struct.elements) [[unlikely]] {
      return SmuStatus::InvalidArgument;
    }
    ConstByteView min_src, max_src;
    if (!pptable.try_subview(min_struct.offset, bytes, &min_src) || !pptable.try_subview(max_struct.offset, bytes, &max_src)) [[unlikely]] {
      return SmuStatus::InvalidArgument;
    }
    if (!ByteView(limit_min_, bytes).copy_from(min_src) || !ByteView(limit_max_, bytes).copy_from(max_src)) [[unlikely]] {
      return SmuStatus::InvalidArgument;
    }
    limit_bytes_ = static_cast<uint32_t>(bytes);
    limit_min_offset_ = min_struct.offset;
    limit_max_offset_ = max_struct.offset;
    const ConstByteView max_view(limit_max_, limit_bytes_);
    SmuField f, e;
    int64_t mask = 0;
    if (!limit_field(true, "FeatureCtrlMask", &f) || !read_field(max_view, f, &mask)) [[unlikely]] return SmuStatus::InvalidArgument;
    uint32_t offered = static_cast<uint32_t>(mask);
    // The fan curve also needs non-zero temperature and PWM limits.
    const uint8_t fan_bit = backend_ == Backend::Smu14_0_2 ? od14::kFanCurve : od13::kFanCurve;
    int64_t temp = 0, pwm = 0;
    const bool temp_ok = limit_field(true, "FanLinearTempPoints", &f) && element_of(f, 0, &e) && read_field(max_view, e, &temp);
    const bool pwm_ok = limit_field(true, "FanLinearPwmPoints", &f) && element_of(f, 0, &e) && read_field(max_view, e, &pwm);
    if (!temp_ok || !pwm_ok || temp == 0 || pwm == 0) offered &= ~(uint32_t{1} << fan_bit);
    offered_ = offered;
    SmuField zone;
    if (!table_field("VoltageOffsetPerZoneBoundary", &zone)) [[unlikely]] return SmuStatus::NotSupported;
    compare_from_ = zone.offset;
  } else {
    // Classic: the caller's limits, one per editable field.
    for (const OdLimit& limit : classic_limits) {
      uint32_t index = 0;
      if (limit.field == nullptr || descriptor(StringView(limit.field), &index) == nullptr || limit.min > limit.max) [[unlikely]] {
        return SmuStatus::InvalidArgument;
      }
      classic_min_[index] = limit.min;
      classic_max_[index] = limit.max;
      classic_limited_ |= uint32_t{1} << index;
    }
  }

  // Step 1: the boot copy and the user copy (FeatureMask: with the mask cleared).
  const ByteView boot_view(boot_, table_bytes_);
  const SmuStatus status = control_.mailbox().table_from_smu(device_, driver_table_, Table::Overdrive, 0, boot_view);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (kind_ == OverdriveKind::FeatureMask && !write_mask(boot_view, 0)) [[unlikely]] return SmuStatus::InvalidArgument;
  if (!user().copy_from(boot()) || !ByteView(sent_, table_bytes_).copy_from(boot())) [[unlikely]] return SmuStatus::InvalidArgument;
  ready_ = true;
  return SmuStatus::Ok;
}

SmuStatus AmdFwOverdrive::check_limits(const Descriptor& d, StringView field, uint32_t index, int64_t value) const {
  if (kind_ == OverdriveKind::Classic) {
    uint32_t di = 0;
    if (descriptor(field, &di) == nullptr) [[unlikely]] return SmuStatus::NotSupported;
    const bool in_range = value >= classic_min_[di] && value <= classic_max_[di];
    return in_range ? SmuStatus::Ok : SmuStatus::InvalidArgument;
  }
  (void)d;
  // FeatureMask: OverDriveLimitsMin / BasicMax of the same name; a scalar limit applies to every element of an array field. A field with
  // no limit in the structure (FanZeroRpmStopTemp on 14.0.2) is bounded by its type only.
  const ConstByteView min_view(limit_min_, limit_bytes_), max_view(limit_max_, limit_bytes_);
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const bool maximum = pass == 1;
    SmuField whole, e;
    if (!limit_field(maximum, field, &whole)) continue;
    const uint32_t at = whole.elements > index ? index : 0;
    int64_t limit = 0;
    if (!element_of(whole, at, &e) || !read_field(maximum ? max_view : min_view, e, &limit)) [[unlikely]] return SmuStatus::InvalidArgument;
    if (maximum ? value > limit : value < limit) [[unlikely]] return SmuStatus::InvalidArgument;
  }
  return SmuStatus::Ok;
}

SmuStatus AmdFwOverdrive::default_voltage(const Descriptor& d, int64_t* stored) {
  SmuField whole, freq;
  int64_t mhz = 0;
  if (d.pair == nullptr || !table_field(StringView(d.pair), &whole) || !element_of(whole, 0, &freq) || !read_field(user(), freq, &mhz))
      [[unlikely]] {
    return SmuStatus::InvalidArgument;
  }
  uint32_t clock = 0;
  SmuStatus status = control_.clock_id(swsmu::Clock::Gfxclk, &clock);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  uint32_t voltage = 0;
  status = control_.mailbox().send(Message::GetVoltageByDpm, (clock << 16) | (static_cast<uint32_t>(mhz) & 0xFFFF), &voltage);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *stored = voltage & 0xFFFF;   // the firmware answers in the field's own unit
  return SmuStatus::Ok;
}

SmuStatus AmdFwOverdrive::set(StringView field, uint32_t index, int64_t value) {
  if (!ready_) [[unlikely]] return SmuStatus::InvalidArgument;
  uint32_t di = 0;
  const Descriptor* d = descriptor(field, &di);
  if (d == nullptr) [[unlikely]] return SmuStatus::NotSupported;
  if (kind_ == OverdriveKind::FeatureMask) {
    if ((offered_ & (uint32_t{1} << d->bit)) == 0) [[unlikely]] return SmuStatus::NotSupported;
  } else {
    if ((classic_limited_ & (uint32_t{1} << di)) == 0) [[unlikely]] return SmuStatus::NotSupported;
    if (d->special == OdSpecial::VddGfxOffset && control_.mp1().is(11, 0, 7) && control_.smu_version() < 0x003A2900) [[unlikely]] {
      return SmuStatus::NotSupported;
    }
  }
  SmuField whole, at;
  if (!table_field(field, &whole)) [[unlikely]] return SmuStatus::NotSupported;
  SmuStatus status = element(whole, index, &at);
  if (status != SmuStatus::Ok) [[unlikely]] return status;

  int64_t stored = value;
  if (d->special == OdSpecial::Voltage) {
    if (value == 0) {
      status = default_voltage(*d, &stored);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
    } else {
      status = check_limits(*d, field, index, value);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      stored = value * 4;   // the voltage field holds mV x 4
    }
  } else {
    status = check_limits(*d, field, index, value);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (!write_field(user(), at, stored)) [[unlikely]] return SmuStatus::InvalidArgument;
  if (kind_ == OverdriveKind::FeatureMask) pending_ |= uint32_t{1} << d->bit;
  return SmuStatus::Ok;
}

SmuStatus AmdFwOverdrive::get(StringView field, uint32_t index, int64_t* value) const {
  if (!ready_) [[unlikely]] return SmuStatus::InvalidArgument;
  SmuField whole, at;
  if (!table_field(field, &whole)) [[unlikely]] return SmuStatus::NotSupported;
  if (!element_of(whole, index, &at) || !read_field(user(), at, value)) [[unlikely]] return SmuStatus::InvalidArgument;
  return SmuStatus::Ok;
}

SmuStatus AmdFwOverdrive::boot_value(StringView field, uint32_t index, int64_t* value) const {
  if (!ready_) [[unlikely]] return SmuStatus::InvalidArgument;
  SmuField whole, at;
  if (!table_field(field, &whole)) [[unlikely]] return SmuStatus::NotSupported;
  if (!element_of(whole, index, &at) || !read_field(boot(), at, value)) [[unlikely]] return SmuStatus::InvalidArgument;
  return SmuStatus::Ok;
}

bool AmdFwOverdrive::fields_equal_boot(uint8_t bit) const {
  for (const Descriptor& d : descriptors_of(backend_)) {
    if (d.bit != bit || d.rule != OdRule::CompareBoot) continue;
    SmuField whole;
    ConstByteView a, b;
    if (!table_field(StringView(d.name), &whole) || !field_bytes(user(), whole, &a) || !field_bytes(boot(), whole, &b)) [[unlikely]] return false;
    if (!a.equals(b)) return false;
  }
  return true;
}

SmuStatus AmdFwOverdrive::upload(ConstByteView table) {
  return control_.mailbox().table_to_smu(device_, driver_table_, Table::Overdrive, 0, table);
}

SmuStatus AmdFwOverdrive::commit(bool* uploaded) {
  *uploaded = false;
  if (!ready_) [[unlikely]] return SmuStatus::InvalidArgument;
  if (kind_ == OverdriveKind::Classic) {
    if (user().equals(sent())) return SmuStatus::Ok;
    const SmuStatus status = upload(user());
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    if (!ByteView(sent_, table_bytes_).copy_from(user())) [[unlikely]] return SmuStatus::InvalidArgument;
    *uploaded = true;
    return SmuStatus::Ok;
  }

  // Step 3: the last committed mask plus this round's edits, only the offered features, minus the features back at their boot values.
  uint32_t mask = (committed_ | pending_) & offered_;
  uint32_t checked = 0;
  for (const Descriptor& d : descriptors_of(backend_)) {
    const uint32_t bit = uint32_t{1} << d.bit;
    if ((mask & bit) == 0) continue;
    if (d.rule == OdRule::CompareBoot && (checked & bit) == 0) {
      checked |= bit;
      if (fields_equal_boot(d.bit)) mask &= ~bit;
    } else if (d.rule == OdRule::PptZero) {
      SmuField whole, at;
      int64_t ppt = 0;
      if (!table_field(StringView(d.name), &whole) || !element_of(whole, 0, &at) || !read_field(user(), at, &ppt)) [[unlikely]] {
        return SmuStatus::InvalidArgument;
      }
      if (ppt == 0) mask &= ~bit;
    }
  }
  ConstByteView now, then;
  if (!ConstByteView(user_, table_bytes_).try_subview(compare_from_, table_bytes_ - compare_from_, &now) ||
      !sent().try_subview(compare_from_, table_bytes_ - compare_from_, &then)) [[unlikely]] {
    return SmuStatus::InvalidArgument;
  }
  if (now.equals(then) && mask == committed_) {
    pending_ = 0;
    return SmuStatus::Ok;
  }
  if (!write_mask(user(), mask)) [[unlikely]] return SmuStatus::InvalidArgument;
  const SmuStatus status = upload(user());
  const bool copied = status == SmuStatus::Ok && ByteView(sent_, table_bytes_).copy_from(user());
  // Then FeatureCtrlMask is cleared in both local copies (the boot copy keeps it cleared from init).
  if (!write_mask(user(), 0)) [[unlikely]] return SmuStatus::InvalidArgument;
  if (status != SmuStatus::Ok) [[unlikely]] return status;   // the edits stay pending
  if (!copied) [[unlikely]] return SmuStatus::InvalidArgument;
  committed_ = mask;
  pending_ = 0;
  *uploaded = true;
  return SmuStatus::Ok;
}

SmuStatus AmdFwOverdrive::resume() {
  if (!ready_) [[unlikely]] return SmuStatus::InvalidArgument;
  if (kind_ == OverdriveKind::Classic) {
    const SmuStatus status = upload(user());
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    return ByteView(sent_, table_bytes_).copy_from(user()) ? SmuStatus::Ok : SmuStatus::InvalidArgument;
  }
  // Step 4: the user copy again, with the committed mask (a copy with a cleared mask would apply nothing).
  if (!write_mask(user(), committed_)) [[unlikely]] return SmuStatus::InvalidArgument;
  const SmuStatus status = upload(user());
  const bool copied = status == SmuStatus::Ok && ByteView(sent_, table_bytes_).copy_from(user());
  if (!write_mask(user(), 0)) [[unlikely]] return SmuStatus::InvalidArgument;
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return copied ? SmuStatus::Ok : SmuStatus::InvalidArgument;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.7

SmuStatus pptable_thermal_limits(Backend backend, ConstByteView pptable, PptableThermalLimits* out) {
  // Two shapes in the companions: a TemperatureLimit array indexed by the header's TEMP_e, or named scalar limits.
  struct Source {
    const char* array;            // the TemperatureLimit path, or nullptr for the scalars
    uint8_t edge, hotspot, mem;   // TEMP_e indices of the array
    const char* scalars[3];       // edge (nullptr: the header has none), hotspot, memory
  };
  Source source{};
  switch (backend) {
    // TEMP_EDGE 0, TEMP_HOTSPOT 1, TEMP_MEM 4 (smu13_driver_if_v13_0_0/7.h, smu14_driver_if_v14_0.h).
    case Backend::Smu13_0_0: case Backend::Smu13_0_7: source = {"SkuTable.TemperatureLimit", 0, 1, 4, {}}; break;
    case Backend::Smu14_0_2: source = {"CustomSkuTable.TemperatureLimit", 0, 1, 4, {}}; break;
    // TEMP_EDGE 0, TEMP_HOTSPOT 1, TEMP_MEM 2 (smu11_driver_if_sienna_cichlid.h).
    case Backend::SiennaCichlid: source = {"TemperatureLimit", 0, 1, 2, {}}; break;
    case Backend::Navi10: case Backend::Arcturus: source = {nullptr, 0, 0, 0, {"TedgeLimit", "ThotspotLimit", "TmemLimit"}}; break;
    // Aldebaran's PPTable has no edge limit.
    case Backend::Aldebaran: source = {nullptr, 0, 0, 0, {nullptr, "ThotspotLimit", "TmemLimit"}}; break;
    default: return SmuStatus::NotSupported;
  }
  int64_t values[3] = {};
  if (source.array != nullptr) {
    SmuField whole;
    if (!swsmu_table_field(backend, Table::Pptable, StringView(source.array), &whole)) [[unlikely]] return SmuStatus::NotSupported;
    const uint32_t indices[3] = {source.edge, source.hotspot, source.mem};
    for (uint32_t i = 0; i < 3; ++i) {
      SmuField at;
      if (!element_of(whole, indices[i], &at) || !read_field(pptable, at, &values[i])) [[unlikely]] return SmuStatus::InvalidArgument;
    }
  } else {
    for (uint32_t i = 0; i < 3; ++i) {
      if (source.scalars[i] == nullptr) continue;   // reported as 0
      SmuField f;
      if (!swsmu_table_field(backend, Table::Pptable, StringView(source.scalars[i]), &f)) [[unlikely]] return SmuStatus::NotSupported;
      if (!read_field(pptable, f, &values[i])) [[unlikely]] return SmuStatus::InvalidArgument;
    }
  }
  out->edge_c = static_cast<int32_t>(values[0]);
  out->hotspot_c = static_cast<int32_t>(values[1]);
  out->memory_c = static_cast<int32_t>(values[2]);
  return SmuStatus::Ok;
}

}  // namespace hardware::amd_fw
