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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

using namespace legacy;   // the atombios.h constants (ATOM_PM_MISCINFO_*)

namespace pp1 = legacy::ATOM_POWERPLAY_INFO;
namespace m1 = legacy::ATOM_POWERMODE_INFO;
namespace m2 = legacy::ATOM_POWERMODE_INFO_V2;
namespace m3 = legacy::ATOM_POWERMODE_INFO_V3;
static_assert(m1::kSize == 21 && m2::kSize == 21 && m3::kSize == 22);
static_assert(legacy::ATOM_POWERPLAY_INFO_V2::asPowerPlayInfo.offset == pp1::asPowerPlayInfo.offset &&
              legacy::ATOM_POWERPLAY_INFO_V3::asPowerPlayInfo.offset == pp1::asPowerPlayInfo.offset);
static_assert(m2::ucVoltageDropIndex.offset == m1::ucVoltageDropIndex.offset && m3::ucNumPciELanes.offset == m1::ucNumPciELanes.offset);

uint32_t clock24(uint16_t low, uint8_t high) { return uint32_t{low} | (uint32_t{high} << 16); }

// 15.4 rule 3: the type tests in order, a later match overriding an earlier one.
void classify(AtomLegacyPowerMode& m) {
  if (m.misc & ATOM_PM_MISCINFO_POWER_SAVING_MODE) m.type = AtomPowerStateType::PowerSave;
  if (m.misc & (ATOM_PM_MISCINFO_DEFAULT_DC_STATE_ENTRY_TRUE | ATOM_PM_MISCINFO_DEFAULT_LOW_DC_STATE_ENTRY_TRUE)) m.type = AtomPowerStateType::Battery;
  if (m.misc & ATOM_PM_MISCINFO_LOAD_BALANCE_EN) m.type = AtomPowerStateType::Balanced;
  if (m.misc & ATOM_PM_MISCINFO_3D_ACCELERATION_EN) {
    m.type = AtomPowerStateType::Performance;
    m.single_display_only = false;
  }
  if (m.misc2 & ATOM_PM_MISCINFO2_SYSTEM_AC_LITE_MODE) m.type = AtomPowerStateType::Balanced;
  if (m.misc & ATOM_PM_MISCINFO_DRIVER_DEFAULT_MODE) {
    m.type = AtomPowerStateType::Default;
    m.default_state = true;
  }
}

}  // namespace

AtomError read_legacy_power_modes(const AmdAtomImage& image, AtomLegacyPowerPlay* power) {
  *power = AtomLegacyPowerPlay();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kPowerPlayInfo);
  if (!table.present()) [[unlikely]] return table.error;
  if (table.frev < 1 || table.frev > 3) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader t(image, table);
  AtomLegacyPowerPlay p;
  p.frev = table.frev;
  p.crev = table.crev;
  uint8_t entry_size = 0, entries = 0, address = 0;
  if (!t.u8(pp1::ucOverdriveThermalController, &p.thermal_controller) || !t.u8(pp1::ucOverdriveI2cLine, &p.thermal_i2c_line) ||
      !t.u8(pp1::ucOverdriveIntBitmap, &p.thermal_int_bitmap) || !t.u8(pp1::ucOverdriveControllerAddress, &address) ||
      !t.u8(pp1::ucSizeOfPowerModeEntry, &entry_size) || !t.u8(pp1::ucNumOfPowerModeEntries, &entries)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  p.thermal_i2c_address = static_cast<uint8_t>(address >> 1);
  // The layout: 22 bytes is V3; 21 bytes is V1 or V2 by format revision (radeon's rule); any other size is not a known layout.
  if (entry_size == m3::kSize) {
    p.layout = 3;
  } else if (entry_size == m1::kSize) {
    p.layout = table.frev == 1 ? 1 : 2;
  } else [[unlikely]] {
    return AtomError::TableMalformed;
  }
  const uint32_t count = entries < kMaxLegacyPowerModes ? entries : kMaxLegacyPowerModes;
  bool any_default = false;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = t.at(pp1::asPowerPlayInfo.offset + i * entry_size).first(entry_size);
    AtomLegacyPowerMode m;
    bool ok;
    if (p.layout == 1) {
      uint16_t sclk = 0, mclk = 0;
      ok = e.u32(m1::ulMiscInfo, &m.misc) && e.u16(m1::usEngineClock, &sclk) && e.u16(m1::usMemoryClock, &mclk);
      m.sclk_10khz = sclk;
      m.mclk_10khz = mclk;
    } else {
      ok = e.u32(m2::ulMiscInfo, &m.misc) && e.u32(m2::ulMiscInfo2, &m.misc2) && e.u32(m2::ulEngineClock, &m.sclk_10khz) &&
           e.u32(m2::ulMemoryClock, &m.mclk_10khz);
    }
    uint8_t drop = 0;
    ok = ok && e.u8(m1::ucVoltageDropIndex, &drop) && e.u8(m1::ucSelectedPanel_RefreshRate, &m.panel_refresh_rate) &&
         e.u8(m1::ucMinTemperature, &m.min_temperature) && e.u8(m1::ucMaxTemperature, &m.max_temperature) && e.u8(m1::ucNumPciELanes, &m.pcie_lanes);
    uint8_t vddci = 0;
    if (ok && p.layout == 3) ok = e.u8(m3::ucVDDCI_VoltageDropIndex, &vddci);
    if (!ok) [[unlikely]] return AtomError::TableMalformed;
    // Rule 1.
    if (m.sclk_10khz == 0 || m.mclk_10khz == 0) continue;
    // Rule 2.
    if (m.misc & (ATOM_PM_MISCINFO_VOLTAGE_DROP_SUPPORT | ATOM_PM_MISCINFO_VOLTAGE_DROP_ACTIVE_HIGH)) {
      m.voltage = AtomModeVoltage::Gpio;
      m.voltage_index = drop;
      m.gpio_active_high = (m.misc & ATOM_PM_MISCINFO_VOLTAGE_DROP_ACTIVE_HIGH) != 0;
    } else if (m.misc & ATOM_PM_MISCINFO_PROGRAM_VOLTAGE) {
      m.voltage = AtomModeVoltage::Vddc;
      m.voltage_index = drop;
      if (p.layout == 3 && (m.misc2 & ATOM_PM_MISCINFO2_VDDCI_DYNAMIC_VOLTAGE_EN)) {
        m.vddci_control = true;
        m.vddci_index = vddci;
      }
    }
    // Rules 3 and 4.
    classify(m);
    if (m.default_state) {
      any_default = true;
      p.default_index = p.count;
    }
    if (p.count == 0 && !m.default_state) m.no_display_only = true;
    p.modes[p.count++] = m;
  }
  // Rule 5.
  if (!any_default && p.count > 0) {
    AtomLegacyPowerMode& last = p.modes[p.count - 1];
    last.default_state = true;
    last.type = AtomPowerStateType::Default;
    last.single_display_only = false;
    last.misc = 0;
    last.misc2 = 0;
    p.default_index = static_cast<uint8_t>(p.count - 1);
  }
  *power = p;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

namespace {
namespace t1 = pplib::ATOM_PPLIB_POWERPLAYTABLE;
namespace t2 = pplib::ATOM_PPLIB_POWERPLAYTABLE2;
namespace t3 = pplib::ATOM_PPLIB_POWERPLAYTABLE3;
namespace t4 = pplib::ATOM_PPLIB_POWERPLAYTABLE4;
namespace t5 = pplib::ATOM_PPLIB_POWERPLAYTABLE5;
namespace tc = pplib::ATOM_PPLIB_THERMALCONTROLLER;
namespace nci = pplib::ATOM_PPLIB_NONCLOCK_INFO;
namespace eh = pplib::ATOM_PPLIB_EXTENDEDHEADER;
constexpr uint32_t kNonClockV1Bytes = 12;   // ATOM_PPLIB_NONCLOCKINFO_VER1
static_assert(kNonClockV1Bytes == pplib::ATOM_PPLIB_NONCLOCKINFO_VER1 && nci::kSize == pplib::ATOM_PPLIB_NONCLOCKINFO_VER2);
static_assert(t1::kSize == 37 && t2::kSize == 40 && t3::kSize == 46 && t4::kSize == 66 && t5::kSize == 88);
}  // namespace

AtomError AmdAtomPowerPlay::open(const AmdAtomImage& image) {
  image_ = nullptr;
  header_ = AtomPplibHeader();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kPowerPlayInfo);
  if (!table.present()) [[unlikely]] return table.error;
  if (table.frev < 4 || table.frev > 6) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader t(image, table);
  AtomPplibHeader h;
  h.frev = table.frev;
  h.crev = table.crev;
  AtomThermalController& th = h.thermal;
  const AtomTableReader thermal = t.at(t1::sThermalController.offset);
  bool ok = t.u8(t1::ucDataRevision, &h.data_revision) && t.u8(t1::ucNumStates, &h.state_count) && t.u8(t1::ucStateEntrySize, &h.state_entry_size) &&
            t.u8(t1::ucClockInfoSize, &h.clock_info_size) && t.u8(t1::ucNonClockSize, &h.non_clock_size) &&
            t.u16(t1::usStateArrayOffset, &h.state_array) && t.u16(t1::usClockInfoArrayOffset, &h.clock_info_array) &&
            t.u16(t1::usNonClockInfoArrayOffset, &h.non_clock_info_array) && t.u16(t1::usBackbiasTime, &h.backbias_time) &&
            t.u16(t1::usVoltageTime, &h.voltage_time) && t.u16(t1::usTableSize, &h.table_size) && t.u32(t1::ulPlatformCaps, &h.platform_caps) &&
            thermal.u8(tc::ucType, &th.type) && thermal.u8(tc::ucI2cLine, &th.i2c_line) && thermal.u8(tc::ucI2cAddress, &th.i2c_address) &&
            thermal.u8(tc::ucFanParameters, &th.fan_parameters) && thermal.u8(tc::ucFanMinRPM, &th.fan_min_rpm) &&
            thermal.u8(tc::ucFanMaxRPM, &th.fan_max_rpm) && thermal.u8(tc::ucFlags, &th.flags) &&
            t.u16(t1::usBootClockInfoOffset, &h.boot_clock_info) && t.u16(t1::usBootNonClockInfoOffset, &h.boot_non_clock_info);
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  // The header revision is the largest POWERPLAYTABLE structure usTableSize covers (and the declared size holds).
  const uint32_t header_bytes = h.table_size < table.size ? h.table_size : table.size;
  h.header_version = header_bytes >= t5::kSize ? 5 : header_bytes >= t4::kSize ? 4 : header_bytes >= t3::kSize ? 3 : header_bytes >= t2::kSize ? 2 : 1;
  if (h.header_version >= 2) {
    ok = t.u8(t2::ucNumCustomThermalPolicy, &h.custom_thermal_policy_count) && t.u16(t2::usCustomThermalPolicyArrayOffset, &h.custom_thermal_policy_array);
  }
  if (ok && h.header_version >= 3) {
    ok = t.u16(t3::usFormatID, &h.format_id) && t.u16(t3::usFanTableOffset, &h.fan_table) && t.u16(t3::usExtendendedHeaderOffset, &h.extended_header);
  }
  if (ok && h.header_version >= 4) {
    ok = t.u32(t4::ulGoldenPPID, &h.golden_pp_id) && t.u32(t4::ulGoldenRevision, &h.golden_revision) &&
         t.u16(t4::usVddcDependencyOnSCLKOffset, &h.vddc_on_sclk) && t.u16(t4::usVddciDependencyOnMCLKOffset, &h.vddci_on_mclk) &&
         t.u16(t4::usVddcDependencyOnMCLKOffset, &h.vddc_on_mclk) && t.u16(t4::usMaxClockVoltageOnDCOffset, &h.max_on_dc) &&
         t.u16(t4::usVddcPhaseShedLimitsTableOffset, &h.phase_shed_limits) && t.u16(t4::usMvddDependencyOnMCLKOffset, &h.mvdd_on_mclk);
  }
  if (ok && h.header_version >= 5) {
    ok = t.u32(t5::ulTDPLimit, &h.tdp_limit) && t.u32(t5::ulNearTDPLimit, &h.near_tdp_limit) && t.u32(t5::ulSQRampingThreshold, &h.sq_ramping_threshold) &&
         t.u16(t5::usCACLeakageTableOffset, &h.cac_leakage_table) && t.u32(t5::ulCACLeakage, &h.cac_leakage) &&
         t.u16(t5::usTDPODLimit, &h.tdp_od_limit) && t.u16(t5::usLoadLineSlope, &h.load_line_slope);
  }
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  if (h.frev == 6) {
    namespace sa = pplib::StateArray;
    namespace ca = pplib::ClockInfoArray;
    namespace na = pplib::NonClockInfoArray;
    if (!t.u8(h.state_array + sa::ucNumEntries.offset, &h.state_count) || !t.u8(h.clock_info_array + ca::ucNumEntries.offset, &h.clock_info_count) ||
        !t.u8(h.clock_info_array + ca::ucEntrySize.offset, &h.clock_info_stride) ||
        !t.u8(h.non_clock_info_array + na::ucNumEntries.offset, &h.non_clock_count) ||
        !t.u8(h.non_clock_info_array + na::ucEntrySize.offset, &h.non_clock_stride)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (h.clock_info_stride == 0) [[unlikely]] return AtomError::TableMalformed;
  } else {
    // The state entry holds the non-clock index and at least nothing else; zero strides cannot address anything.
    if (h.state_entry_size == 0 || h.clock_info_size == 0 || h.non_clock_size == 0) [[unlikely]] return AtomError::TableMalformed;
    h.clock_info_stride = h.clock_info_size;
    h.non_clock_stride = h.non_clock_size;
  }
  image_ = &image;
  table_ = table;
  header_ = h;
  return AtomError::None;
}

uint32_t AmdAtomPowerPlay::state_count() const { return image_ ? header_.state_count : 0; }

AtomError AmdAtomPowerPlay::state_v6_offset(uint32_t index, uint32_t* offset) const {
  namespace s2 = pplib::ATOM_PPLIB_STATE_V2;
  const AtomTableReader t(*image_, table_);
  uint32_t at = uint32_t{header_.state_array} + pplib::StateArray::states.offset;
  for (uint32_t i = 0; i < index; ++i) {
    uint8_t levels = 0;
    if (!t.u8(at + s2::ucNumDPMLevels.offset, &levels)) [[unlikely]] return AtomError::TableMalformed;
    at += s2::clockInfoIndex.offset + levels;
  }
  *offset = at;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::state(uint32_t index, AtomPplibState* out) const {
  *out = AtomPplibState();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  if (index >= header_.state_count) [[unlikely]] return AtomError::BadArgument;
  const AtomTableReader t(*image_, table_);
  AtomPplibState s;
  if (header_.frev == 6) {
    namespace s2 = pplib::ATOM_PPLIB_STATE_V2;
    uint32_t at = 0;
    if (const AtomError e = state_v6_offset(index, &at); e != AtomError::None) [[unlikely]] return e;
    if (!t.u8(at + s2::ucNumDPMLevels.offset, &s.level_count) || !t.u8(at + s2::nonClockInfoIndex.offset, &s.non_clock_index)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    for (uint32_t i = 0; i < s.level_count; ++i) {
      if (!t.u8(at + s2::clockInfoIndex.offset + i, &s.clock_indices[i])) [[unlikely]] return AtomError::TableMalformed;
    }
  } else {
    namespace st = pplib::ATOM_PPLIB_STATE;
    const uint32_t at = uint32_t{header_.state_array} + index * header_.state_entry_size;
    if (!t.u8(at + st::ucNonClockStateIndex.offset, &s.non_clock_index)) [[unlikely]] return AtomError::TableMalformed;
    s.level_count = static_cast<uint8_t>(header_.state_entry_size - 1);
    for (uint32_t i = 0; i < s.level_count; ++i) {
      if (!t.u8(at + st::ucClockStateIndices.offset + i, &s.clock_indices[i])) [[unlikely]] return AtomError::TableMalformed;
    }
  }
  *out = s;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::non_clock_info(uint8_t index, AtomPplibNonClockInfo* info) const {
  *info = AtomPplibNonClockInfo();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  const AtomTableReader t(*image_, table_);
  uint32_t at = 0, stride = 0;
  if (header_.frev == 6) {
    if (index >= header_.non_clock_count) [[unlikely]] return AtomError::BadArgument;
    stride = nci::kSize;   // fixed ATOM_PPLIB_NONCLOCK_INFO entries (15.4)
    at = uint32_t{header_.non_clock_info_array} + pplib::NonClockInfoArray::nonClockInfo.offset + index * stride;
  } else {
    stride = header_.non_clock_stride;
    at = uint32_t{header_.non_clock_info_array} + index * stride;
  }
  const AtomTableReader e = t.at(at).first(stride);
  if (!e.covers(0, stride) || stride < kNonClockV1Bytes) [[unlikely]] return AtomError::TableMalformed;
  AtomPplibNonClockInfo n;
  if (!e.u16(nci::usClassification, &n.classification) || !e.u8(nci::ucMinTemperature, &n.min_temperature) ||
      !e.u8(nci::ucMaxTemperature, &n.max_temperature) || !e.u32(nci::ulCapsAndSettings, &n.caps) || !e.u8(nci::ucRequiredPower, &n.required_power)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  // The 24-byte version adds classification2 and the UVD clocks; the 12-byte version 1 has classification2 only when the stride covers it.
  (void)e.u16(nci::usClassification2, &n.classification2);
  if (stride >= nci::kSize && (!e.u32(nci::ulVCLK, &n.vclk) || !e.u32(nci::ulDCLK, &n.dclk))) [[unlikely]] return AtomError::TableMalformed;
  *info = n;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::clock_info(uint8_t index, AtomPplibClockKind kind, AtomPplibClockInfo* info) const {
  *info = AtomPplibClockInfo();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  const AtomTableReader t(*image_, table_);
  uint32_t at = 0;
  if (header_.frev == 6) {
    if (index >= header_.clock_info_count) [[unlikely]] return AtomError::BadArgument;
    at = uint32_t{header_.clock_info_array} + pplib::ClockInfoArray::clockInfo.offset + uint32_t{index} * header_.clock_info_stride;
  } else {
    at = uint32_t{header_.clock_info_array} + uint32_t{index} * header_.clock_info_stride;
  }
  const AtomTableReader e = t.at(at).first(header_.clock_info_stride);
  AtomPplibClockInfo c;
  uint16_t sl = 0, ml = 0;
  uint8_t sh = 0, mh = 0;
  bool ok = false;
  switch (kind) {
    case AtomPplibClockKind::R600: {
      namespace r = pplib::ATOM_PPLIB_R600_CLOCK_INFO;
      ok = e.u16(r::usEngineClockLow, &sl) && e.u8(r::ucEngineClockHigh, &sh) && e.u16(r::usMemoryClockLow, &ml) && e.u8(r::ucMemoryClockHigh, &mh) &&
           e.u16(r::usVDDC, &c.vddc) && e.u32(r::ulFlags, &c.flags);
      break;
    }
    case AtomPplibClockKind::Rs780: {
      namespace r = pplib::ATOM_PPLIB_RS780_CLOCK_INFO;
      uint16_t hl = 0;
      uint8_t hh = 0;
      ok = e.u16(r::usLowEngineClockLow, &sl) && e.u8(r::ucLowEngineClockHigh, &sh) && e.u16(r::usHighEngineClockLow, &hl) &&
           e.u8(r::ucHighEngineClockHigh, &hh) && e.u16(r::usMemoryClockLow, &ml) && e.u8(r::ucMemoryClockHigh, &mh) && e.u16(r::usVDDC, &c.vddc) &&
           e.u8(r::ucMaxHTLinkWidth, &c.ht_max_width) && e.u8(r::ucMinHTLinkWidth, &c.ht_min_width) && e.u16(r::usHTLinkFreq, &c.ht_link_freq) &&
           e.u32(r::ulFlags, &c.flags);
      c.sclk_high_10khz = clock24(hl, hh);
      break;
    }
    case AtomPplibClockKind::Evergreen: {
      namespace r = pplib::ATOM_PPLIB_EVERGREEN_CLOCK_INFO;
      ok = e.u16(r::usEngineClockLow, &sl) && e.u8(r::ucEngineClockHigh, &sh) && e.u16(r::usMemoryClockLow, &ml) && e.u8(r::ucMemoryClockHigh, &mh) &&
           e.u16(r::usVDDC, &c.vddc) && e.u16(r::usVDDCI, &c.vddci) && e.u32(r::ulFlags, &c.flags);
      break;
    }
    case AtomPplibClockKind::SouthernIslands: {
      namespace r = pplib::ATOM_PPLIB_SI_CLOCK_INFO;
      ok = e.u16(r::usEngineClockLow, &sl) && e.u8(r::ucEngineClockHigh, &sh) && e.u16(r::usMemoryClockLow, &ml) && e.u8(r::ucMemoryClockHigh, &mh) &&
           e.u16(r::usVDDC, &c.vddc) && e.u16(r::usVDDCI, &c.vddci) && e.u8(r::ucPCIEGen, &c.pcie_gen) && e.u32(r::ulFlags, &c.flags);
      break;
    }
    case AtomPplibClockKind::SeaIslands: {
      namespace r = pplib::ATOM_PPLIB_CI_CLOCK_INFO;
      ok = e.u16(r::usEngineClockLow, &sl) && e.u8(r::ucEngineClockHigh, &sh) && e.u16(r::usMemoryClockLow, &ml) && e.u8(r::ucMemoryClockHigh, &mh) &&
           e.u8(r::ucPCIEGen, &c.pcie_gen) && e.u16(r::usPCIELane, &c.pcie_lanes);
      break;
    }
    case AtomPplibClockKind::Sumo:
    case AtomPplibClockKind::Kaveri: {
      namespace r = pplib::ATOM_PPLIB_SUMO_CLOCK_INFO;
      static_assert(r::vddcIndex.offset == pplib::ATOM_PPLIB_KV_CLOCK_INFO::vddcIndex.offset &&
                    r::tdpLimit.offset == pplib::ATOM_PPLIB_KV_CLOCK_INFO::tdpLimit.offset);
      ok = e.u16(r::usEngineClockLow, &sl) && e.u8(r::ucEngineClockHigh, &sh) && e.u8(r::vddcIndex, &c.vddc_index) && e.u16(r::tdpLimit, &c.tdp_limit);
      break;
    }
    case AtomPplibClockKind::Carrizo:
      ok = e.u8(pplib::ATOM_PPLIB_CZ_CLOCK_INFO::index, &c.index);
      break;
  }
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  c.sclk_10khz = clock24(sl, sh);
  c.mclk_10khz = clock24(ml, mh);
  *info = c;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::extended_header(AtomPplibExtendedHeader* ext) const {
  *ext = AtomPplibExtendedHeader();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  if (header_.header_version < 3 || header_.extended_header == 0) return AtomError::TableMissing;
  const AtomTableReader e = AtomTableReader(*image_, table_).at(header_.extended_header);
  AtomPplibExtendedHeader x;
  if (!e.u16(eh::usSize, &x.size)) [[unlikely]] return AtomError::TableMalformed;
  const AtomTableReader h = e.first(x.size);
  // Each field exists only when usSize covers it (the header grew field by field).
  auto field16 = [&](AtomField f, uint16_t* out) { return !h.covers(f) || h.u16(f, out); };
  auto field32 = [&](AtomField f, uint32_t* out) { return !h.covers(f) || h.u32(f, out); };
  if (!field32(eh::ulMaxEngineClock, &x.max_sclk_10khz) || !field32(eh::ulMaxMemoryClock, &x.max_mclk_10khz) || !field16(eh::usVCETableOffset, &x.vce) ||
      !field16(eh::usUVDTableOffset, &x.uvd) || !field16(eh::usSAMUTableOffset, &x.samu) || !field16(eh::usPPMTableOffset, &x.ppm) ||
      !field16(eh::usACPTableOffset, &x.acp) || !field16(eh::usPowerTuneTableOffset, &x.power_tune) ||
      !field16(eh::usSclkVddgfxTableOffset, &x.sclk_vddgfx) || !field16(eh::usVQBudgetingTableOffset, &x.vq_budgeting)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  *ext = x;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::fan_table(AtomFanTable* fan) const {
  *fan = AtomFanTable();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  if (header_.header_version < 3 || header_.fan_table == 0) return AtomError::TableMissing;
  namespace f1 = pplib::ATOM_PPLIB_FANTABLE;
  namespace f2 = pplib::ATOM_PPLIB_FANTABLE2;
  namespace f3 = pplib::ATOM_PPLIB_FANTABLE3;
  namespace f4 = pplib::ATOM_PPLIB_FANTABLE4;
  namespace f5 = pplib::ATOM_PPLIB_FANTABLE5;
  const AtomTableReader e = AtomTableReader(*image_, table_).at(header_.fan_table);
  AtomFanTable f;
  bool ok = e.u8(f1::ucFanTableFormat, &f.format) && e.u8(f1::ucTHyst, &f.t_hyst) && e.u16(f1::usTMin, &f.t_min) && e.u16(f1::usTMed, &f.t_med) &&
            e.u16(f1::usTHigh, &f.t_high) && e.u16(f1::usPWMMin, &f.pwm_min) && e.u16(f1::usPWMMed, &f.pwm_med) && e.u16(f1::usPWMHigh, &f.pwm_high);
  // The format byte says which of the grown structures follows (FANTABLE2-5).
  if (ok && f.format >= 2) ok = e.u16(f2::usTMax, &f.t_max);
  if (ok && f.format >= 3) {
    ok = e.u8(f3::ucFanControlMode, &f.control_mode) && e.u16(f3::usFanPWMMax, &f.pwm_max) && e.u16(f3::usFanOutputSensitivity, &f.output_sensitivity);
  }
  if (ok && f.format >= 4) ok = e.u16(f4::usFanRPMMax, &f.rpm_max);
  if (ok && f.format >= 5) {
    ok = e.u16(f5::usFanCurrentLow, &f.current_low) && e.u16(f5::usFanCurrentHigh, &f.current_high) && e.u16(f5::usFanRPMLow, &f.rpm_low) &&
         e.u16(f5::usFanRPMHigh, &f.rpm_high);
  }
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  *fan = f;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::clock_voltage_table(AtomPplibTableKind kind, AtomClockVoltageTable* out) const {
  out->count = 0;
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  uint16_t offset = 0;
  uint32_t skip = 0;   // SAMU and ACP tables start with a revision byte
  switch (kind) {
    case AtomPplibTableKind::VddcOnSclk: offset = header_.header_version >= 4 ? header_.vddc_on_sclk : 0; break;
    case AtomPplibTableKind::VddciOnMclk: offset = header_.header_version >= 4 ? header_.vddci_on_mclk : 0; break;
    case AtomPplibTableKind::VddcOnMclk: offset = header_.header_version >= 4 ? header_.vddc_on_mclk : 0; break;
    case AtomPplibTableKind::MvddOnMclk: offset = header_.header_version >= 4 ? header_.mvdd_on_mclk : 0; break;
    case AtomPplibTableKind::MaxOnDc: offset = header_.header_version >= 4 ? header_.max_on_dc : 0; break;
    case AtomPplibTableKind::PhaseShedding: offset = header_.header_version >= 4 ? header_.phase_shed_limits : 0; break;
    case AtomPplibTableKind::SclkVddgfx:
    case AtomPplibTableKind::Samu:
    case AtomPplibTableKind::Acp: {
      AtomPplibExtendedHeader ext;
      if (const AtomError e = extended_header(&ext); e != AtomError::None) return e;
      offset = kind == AtomPplibTableKind::SclkVddgfx ? ext.sclk_vddgfx : kind == AtomPplibTableKind::Samu ? ext.samu : ext.acp;
      skip = kind == AtomPplibTableKind::SclkVddgfx ? 0 : pplib::ATOM_PPLIB_SAMU_Table::limits.offset;
      static_assert(pplib::ATOM_PPLIB_SAMU_Table::limits.offset == pplib::ATOM_PPLIB_ACP_Table::limits.offset);
      break;
    }
  }
  if (offset == 0) return AtomError::TableMissing;
  const AtomTableReader t = AtomTableReader(*image_, table_).at(uint32_t{offset} + skip);
  uint8_t count = 0;
  if (!t.u8(0, &count)) [[unlikely]] return AtomError::TableMalformed;   // ucNumEntries / numEntries, first byte of every one of them
  for (uint32_t i = 0; i < count; ++i) {
    AtomClockVoltageRecord& r = out->records[i];
    bool ok = false;
    switch (kind) {
      case AtomPplibTableKind::VddcOnSclk:
      case AtomPplibTableKind::VddciOnMclk:
      case AtomPplibTableKind::VddcOnMclk:
      case AtomPplibTableKind::MvddOnMclk:
      case AtomPplibTableKind::SclkVddgfx: {
        namespace d = pplib::ATOM_PPLIB_Clock_Voltage_Dependency_Record;
        const AtomTableReader e = t.at(pplib::ATOM_PPLIB_Clock_Voltage_Dependency_Table::entries.offset + i * d::kSize);
        uint16_t low = 0;
        uint8_t high = 0;
        ok = e.u16(d::usClockLow, &low) && e.u8(d::ucClockHigh, &high) && e.u16(d::usVoltage, &r.voltage);
        r.clock_10khz = clock24(low, high);
        break;
      }
      case AtomPplibTableKind::MaxOnDc: {
        namespace d = pplib::ATOM_PPLIB_Clock_Voltage_Limit_Record;
        const AtomTableReader e = t.at(pplib::ATOM_PPLIB_Clock_Voltage_Limit_Table::entries.offset + i * d::kSize);
        uint16_t sl = 0, ml = 0;
        uint8_t sh = 0, mh = 0;
        ok = e.u16(d::usSclkLow, &sl) && e.u8(d::ucSclkHigh, &sh) && e.u16(d::usMclkLow, &ml) && e.u8(d::ucMclkHigh, &mh) && e.u16(d::usVddc, &r.voltage) &&
             e.u16(d::usVddci, &r.vddci);
        r.clock_10khz = clock24(sl, sh);
        r.mclk_10khz = clock24(ml, mh);
        break;
      }
      case AtomPplibTableKind::PhaseShedding: {
        namespace d = pplib::ATOM_PPLIB_PhaseSheddingLimits_Record;
        const AtomTableReader e = t.at(pplib::ATOM_PPLIB_PhaseSheddingLimits_Table::entries.offset + i * d::kSize);
        uint16_t sl = 0, ml = 0;
        uint8_t sh = 0, mh = 0;
        ok = e.u16(d::usVoltage, &r.voltage) && e.u16(d::usSclkLow, &sl) && e.u8(d::ucSclkHigh, &sh) && e.u16(d::usMclkLow, &ml) && e.u8(d::ucMclkHigh, &mh);
        r.clock_10khz = clock24(sl, sh);
        r.mclk_10khz = clock24(ml, mh);
        break;
      }
      case AtomPplibTableKind::Samu:
      case AtomPplibTableKind::Acp: {
        namespace d = pplib::ATOM_PPLIB_SAMClk_Voltage_Limit_Record;
        static_assert(d::usSAMClockLow.offset == pplib::ATOM_PPLIB_ACPClk_Voltage_Limit_Record::usACPClockLow.offset &&
                      d::kSize == pplib::ATOM_PPLIB_ACPClk_Voltage_Limit_Record::kSize);
        const AtomTableReader e = t.at(pplib::ATOM_PPLIB_SAMClk_Voltage_Limit_Table::entries.offset + i * d::kSize);
        uint16_t low = 0;
        uint8_t high = 0;
        ok = e.u16(d::usVoltage, &r.voltage) && e.u16(d::usSAMClockLow, &low) && e.u8(d::ucSAMClockHigh, &high);
        r.clock_10khz = clock24(low, high);
        break;
      }
    }
    if (!ok) [[unlikely]] {
      out->count = 0;
      return AtomError::TableMalformed;
    }
  }
  out->count = count;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::cac_leakage_table(AtomCacLeakageTable* out) const {
  out->count = 0;
  out->new_format = false;
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  if (header_.header_version < 5 || header_.cac_leakage_table == 0) return AtomError::TableMissing;
  namespace d = pplib::_ATOM_PPLIB_CAC_Leakage_Record;
  const AtomTableReader t = AtomTableReader(*image_, table_).at(header_.cac_leakage_table);
  uint8_t count = 0;
  if (!t.u8(pplib::ATOM_PPLIB_CAC_Leakage_Table::ucNumEntries, &count)) [[unlikely]] return AtomError::TableMalformed;
  const bool new_format = (header_.platform_caps & pplib::ATOM_PP_PLATFORM_CAP_NEW_CAC_VOLTAGE) != 0;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = t.at(pplib::ATOM_PPLIB_CAC_Leakage_Table::entries.offset + i * d::kSize);
    AtomCacLeakageTable::Record& r = out->records[i];
    const bool ok = new_format ? e.u16(d::usVddc1, &r.vddc1) && e.u16(d::usVddc2, &r.vddc2) && e.u16(d::usVddc3, &r.vddc3)
                               : e.u16(d::usVddc, &r.vddc) && e.u32(d::ulLeakageValue, &r.leakage);
    if (!ok) [[unlikely]] return AtomError::TableMalformed;
  }
  out->count = count;
  out->new_format = new_format;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::ext_table(uint16_t AtomPplibExtendedHeader::*which, AtomTableReader* reader) const {
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  AtomPplibExtendedHeader ext;
  if (const AtomError e = extended_header(&ext); e != AtomError::None) return e;
  const uint16_t offset = ext.*which;
  if (offset == 0) return AtomError::TableMissing;
  *reader = AtomTableReader(*image_, table_).at(offset);
  return AtomError::None;
}

namespace {

namespace vci = pplib::VCEClockInfo;
namespace vca = pplib::VCEClockInfoArray;
namespace vlr = pplib::ATOM_PPLIB_VCE_Clock_Voltage_Limit_Record;
namespace vlt = pplib::ATOM_PPLIB_VCE_Clock_Voltage_Limit_Table;
namespace vsr = pplib::ATOM_PPLIB_VCE_State_Record;
namespace vst = pplib::ATOM_PPLIB_VCE_State_Table;
namespace uci = pplib::UVDClockInfo;
namespace uca = pplib::UVDClockInfoArray;
namespace ulr = pplib::ATOM_PPLIB_UVD_Clock_Voltage_Limit_Record;
namespace ult = pplib::ATOM_PPLIB_UVD_Clock_Voltage_Limit_Table;
namespace pt0 = pplib::ATOM_PPLIB_POWERTUNE_Table;
namespace pt1 = pplib::ATOM_PPLIB_POWERTUNE_Table_V1;
namespace ptt = pplib::ATOM_PowerTune_Table;
namespace ppm = pplib::ATOM_PPLIB_PPM_Table;
namespace vqr = pplib::ATOM_PPLIB_VQ_Budgeting_Record;
namespace vqt = pplib::ATOM_PPLIB_VQ_Budgeting_Table;
static_assert(vca::entries.offset == 1 && vlt::entries.offset == 1 && vst::entries.offset == 1 && uca::entries.offset == 1 &&
              ult::entries.offset == 1 && vqt::entries.offset == 2);
static_assert(pplib::ATOM_PPLIB_VCE_Table::kSize == 1 && pplib::ATOM_PPLIB_UVD_Table::kSize == 1 && pt0::power_tune_table.offset == pt1::power_tune_table.offset);

}  // namespace

AtomError AmdAtomPowerPlay::vce_table(AtomPplibVceTable* out) const {
  out->revision = 0;
  out->clock_count = out->limit_count = out->state_count = 0;
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  AtomTableReader t(*image_, table_);
  if (const AtomError e = ext_table(&AtomPplibExtendedHeader::vce, &t); e != AtomError::None) return e;
  // revid, then the VCEClockInfoArray, then the limit table, then the state table, each right after the one before.
  uint8_t revision = 0, clocks = 0, limits = 0, states = 0;
  if (!t.u8(pplib::ATOM_PPLIB_VCE_Table::revid, &revision)) [[unlikely]] return AtomError::TableMalformed;
  const AtomTableReader ca = t.at(pplib::ATOM_PPLIB_VCE_Table::kSize);
  if (!ca.u8(vca::ucNumEntries, &clocks)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < clocks; ++i) {
    const AtomTableReader e = ca.at(vca::entries.offset + i * vci::kSize);
    uint16_t el = 0, cl = 0;
    uint8_t eh = 0, ch = 0;
    if (!e.u16(vci::usEVClkLow, &el) || !e.u8(vci::ucEVClkHigh, &eh) || !e.u16(vci::usECClkLow, &cl) || !e.u8(vci::ucECClkHigh, &ch)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    out->clocks[i] = {clock24(el, eh), clock24(cl, ch)};
  }
  const AtomTableReader lt = ca.at(vca::entries.offset + uint32_t{clocks} * vci::kSize);
  if (!lt.u8(vlt::numEntries, &limits)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < limits; ++i) {
    const AtomTableReader e = lt.at(vlt::entries.offset + i * vlr::kSize);
    AtomPplibVceTable::Limit l;
    if (!e.u16(vlr::usVoltage, &l.voltage) || !e.u8(vlr::ucVCEClockInfoIndex, &l.clock_index) || l.clock_index >= clocks) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    l.evclk_10khz = out->clocks[l.clock_index].evclk_10khz;
    l.ecclk_10khz = out->clocks[l.clock_index].ecclk_10khz;
    out->limits[i] = l;
  }
  const AtomTableReader st = lt.at(vlt::entries.offset + uint32_t{limits} * vlr::kSize);
  if (!st.u8(vst::numEntries, &states)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < states; ++i) {
    const AtomTableReader e = st.at(vst::entries.offset + i * vsr::kSize);
    AtomPplibVceTable::State s;
    if (!e.u8(vsr::ucVCEClockInfoIndex, &s.vce_clock_index) || !e.u8(vsr::ucClockInfoIndex, &s.clock_info_index) || s.vce_clock_index >= clocks)
        [[unlikely]] {
      return AtomError::TableMalformed;
    }
    s.evclk_10khz = out->clocks[s.vce_clock_index].evclk_10khz;
    s.ecclk_10khz = out->clocks[s.vce_clock_index].ecclk_10khz;
    out->states[i] = s;
  }
  out->revision = revision;
  out->clock_count = clocks;
  out->limit_count = limits;
  out->state_count = states;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::uvd_table(AtomPplibUvdTable* out) const {
  out->revision = 0;
  out->clock_count = out->limit_count = 0;
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  AtomTableReader t(*image_, table_);
  if (const AtomError e = ext_table(&AtomPplibExtendedHeader::uvd, &t); e != AtomError::None) return e;
  uint8_t revision = 0, clocks = 0, limits = 0;
  if (!t.u8(pplib::ATOM_PPLIB_UVD_Table::revid, &revision)) [[unlikely]] return AtomError::TableMalformed;
  const AtomTableReader ca = t.at(pplib::ATOM_PPLIB_UVD_Table::kSize);
  if (!ca.u8(uca::ucNumEntries, &clocks)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < clocks; ++i) {
    const AtomTableReader e = ca.at(uca::entries.offset + i * uci::kSize);
    uint16_t vl = 0, dl = 0;
    uint8_t vh = 0, dh = 0;
    if (!e.u16(uci::usVClkLow, &vl) || !e.u8(uci::ucVClkHigh, &vh) || !e.u16(uci::usDClkLow, &dl) || !e.u8(uci::ucDClkHigh, &dh)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    out->clocks[i] = {clock24(vl, vh), clock24(dl, dh)};
  }
  const AtomTableReader lt = ca.at(uca::entries.offset + uint32_t{clocks} * uci::kSize);
  if (!lt.u8(ult::numEntries, &limits)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < limits; ++i) {
    const AtomTableReader e = lt.at(ult::entries.offset + i * ulr::kSize);
    AtomPplibUvdTable::Limit l;
    if (!e.u16(ulr::usVoltage, &l.voltage) || !e.u8(ulr::ucUVDClockInfoIndex, &l.clock_index) || l.clock_index >= clocks) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    l.vclk_10khz = out->clocks[l.clock_index].vclk_10khz;
    l.dclk_10khz = out->clocks[l.clock_index].dclk_10khz;
    out->limits[i] = l;
  }
  out->revision = revision;
  out->clock_count = clocks;
  out->limit_count = limits;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::power_tune_table(AtomPplibPowerTune* out) const {
  *out = AtomPplibPowerTune();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  AtomTableReader t(*image_, table_);
  if (const AtomError e = ext_table(&AtomPplibExtendedHeader::power_tune, &t); e != AtomError::None) return e;
  AtomPplibPowerTune p;
  const AtomTableReader pt = t.at(pt0::power_tune_table.offset);
  if (!t.u8(pt0::revid, &p.revision) || !pt.u16(ptt::usTDP, &p.tdp) || !pt.u16(ptt::usConfigurableTDP, &p.configurable_tdp) ||
      !pt.u16(ptt::usTDC, &p.tdc) || !pt.u16(ptt::usBatteryPowerLimit, &p.battery_power_limit) ||
      !pt.u16(ptt::usSmallPowerLimit, &p.small_power_limit) || !pt.u16(ptt::usLowCACLeakage, &p.low_cac_leakage) ||
      !pt.u16(ptt::usHighCACLeakage, &p.high_cac_leakage)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (p.revision >= 1) {
    if (!t.u16(pt1::usMaximumPowerDeliveryLimit, &p.maximum_power_delivery_limit) || !t.u16(pt1::usTjMax, &p.tj_max)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    p.has_v1 = true;
  }
  *out = p;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::ppm_table(AtomPplibPpm* out) const {
  *out = AtomPplibPpm();
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  AtomTableReader t(*image_, table_);
  if (const AtomError e = ext_table(&AtomPplibExtendedHeader::ppm, &t); e != AtomError::None) return e;
  AtomPplibPpm p;
  if (!t.u8(ppm::ucRevId, &p.revision) || !t.u8(ppm::ucPpmDesign, &p.ppm_design) || !t.u16(ppm::usCpuCoreNumber, &p.cpu_core_number) ||
      !t.u32(ppm::ulPlatformTDP, &p.platform_tdp) || !t.u32(ppm::ulSmallACPlatformTDP, &p.small_ac_platform_tdp) ||
      !t.u32(ppm::ulPlatformTDC, &p.platform_tdc) || !t.u32(ppm::ulSmallACPlatformTDC, &p.small_ac_platform_tdc) ||
      !t.u32(ppm::ulApuTDP, &p.apu_tdp) || !t.u32(ppm::ulDGpuTDP, &p.dgpu_tdp) || !t.u32(ppm::ulDGpuUlvPower, &p.dgpu_ulv_power) ||
      !t.u32(ppm::ulTjmax, &p.tj_max)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  *out = p;
  return AtomError::None;
}

AtomError AmdAtomPowerPlay::vq_budgeting_table(AtomPplibVqBudgeting* out) const {
  out->revision = 0;
  out->count = 0;
  if (!image_) [[unlikely]] return AtomError::NotOpen;
  AtomTableReader t(*image_, table_);
  if (const AtomError e = ext_table(&AtomPplibExtendedHeader::vq_budgeting, &t); e != AtomError::None) return e;
  uint8_t revision = 0, count = 0;
  if (!t.u8(vqt::revid, &revision) || !t.u8(vqt::numEntries, &count)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = t.at(vqt::entries.offset + i * vqr::kSize);
    AtomPplibVqBudgeting::Record& r = out->records[i];
    if (!e.u32(vqr::ulDeviceID, &r.device_id) || !e.u32(vqr::ulSustainableSOCPowerLimitLow, &r.sustainable_soc_power_limit_low) ||
        !e.u32(vqr::ulSustainableSOCPowerLimitHigh, &r.sustainable_soc_power_limit_high) || !e.u32(vqr::ulDClk, &r.dclk) ||
        !e.u32(vqr::ulEClk, &r.eclk) || !e.u32(vqr::ulDispSclk, &r.disp_sclk) || !e.u8(vqr::ucDispConfig, &r.disp_config)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
  }
  out->revision = revision;
  out->count = count;
  return AtomError::None;
}

AtomError default_power_state(const AtomFirmwareInfo& info, AtomDefaultPowerState* state) {
  *state = AtomDefaultPowerState();
  if (!info.boot_values_present || info.boot_sclk_10khz == 0 || info.boot_mclk_10khz == 0) [[unlikely]] return AtomError::NoClocks;
  state->sclk_10khz = info.boot_sclk_10khz;
  state->mclk_10khz = info.boot_mclk_10khz;
  return AtomError::None;
}

}  // namespace hardware::amd_atom
