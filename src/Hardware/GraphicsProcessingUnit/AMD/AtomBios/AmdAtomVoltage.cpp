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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

constexpr uint32_t kHeaderBytes = 4;
namespace h3 = legacy::ATOM_VOLTAGE_OBJECT_HEADER_V3;
namespace h4 = fw::atom_voltage_object_header_v4;
static_assert(h3::usSize.offset == h4::object_size.offset && h3::ucVoltageType.offset == h4::voltage_type.offset &&
              h3::ucVoltageMode.offset == h4::voltage_mode.offset && h3::kSize == kHeaderBytes);
static_assert(kVoltageObjGpioLut == legacy::VOLTAGE_OBJ_GPIO_LUT && kVoltageObjSvid2 == legacy::VOLTAGE_OBJ_SVID2 &&
              kVoltageObjEvv == legacy::VOLTAGE_OBJ_EVV && kVoltageObjMergedPower == fw::VOLTAGE_OBJ_MERGED_POWER &&
              kVoltageObjVrI2cInitSeq == legacy::VOLTAGE_OBJ_VR_I2C_INIT_SEQ && kVoltageObjHigh1StateLeakageLut == legacy::VOLTAGE_OBJ_HIGH1_STATE_LEAKAGE_LUT);
static_assert(kVoltageTypeVddc == legacy::VOLTAGE_TYPE_VDDC && kVoltageTypeVddci == legacy::VOLTAGE_TYPE_VDDCI &&
              kVoltageTypeVddgfx == legacy::VOLTAGE_TYPE_VDDGFX);

AtomError open_table(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

// The object as a reader limited to its own declared size (it was checked to lie inside the table by the walk).
AtomTableReader object_reader(const AmdAtomImage& image, const AtomVoltageObject& object) {
  return AtomTableReader(image, object.offset, object.size);
}

bool leakage_mode(uint8_t mode) {
  return mode == kVoltageObjPowerBoostLeakageLut || mode == kVoltageObjHighStateLeakageLut || mode == kVoltageObjHigh1StateLeakageLut;
}

}  // namespace

// The walk of 15.5: objects from after the header while inside the declared size. `visit` returns true to stop.
template <class Visit>
AtomError walk_voltage_objects(const AmdAtomImage& image, Visit&& visit) {
  AtomTable table;
  if (const AtomError e = open_table(image, data::kVoltageObjectInfo, &table); e != AtomError::None) [[unlikely]] return e;
  const bool v3 = table.frev == 3 && table.crev == 1, v4 = table.frev == 4 && table.crev == 1;
  if (!v3 && !v4) [[unlikely]] return AtomError::BadRevision;
  static_assert(legacy::ATOM_VOLTAGE_OBJECT_INFO_V3_1::asVoltageObj.offset == kHeaderBytes &&
                fw::atom_voltage_objects_info_v4_1::voltage_object.offset == kHeaderBytes);
  const AtomTableReader t(image, table);
  uint32_t at = kHeaderBytes;
  // Every object is at least its 4-byte header, so the walk ends within size / 4 steps.
  while (at < table.size) {
    const AtomTableReader o = t.at(at);
    AtomVoltageObject object;
    if (!o.u8(h3::ucVoltageType, &object.type) || !o.u8(h3::ucVoltageMode, &object.mode) || !o.u16(h3::usSize, &object.size)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (object.size < kHeaderBytes || object.size > o.remaining()) [[unlikely]] return AtomError::TableMalformed;
    object.offset = o.image_offset(0);
    object.atomfirmware = v4;
    if (visit(object)) break;
    at += object.size;
  }
  return AtomError::None;
}

AtomError list_voltage_objects(const AmdAtomImage& image, AtomVoltageObject* objects, uint32_t capacity, uint32_t* count) {
  *count = 0;
  uint32_t n = 0;
  const AtomError e = walk_voltage_objects(image, [&](const AtomVoltageObject& object) {
    if (n < capacity) objects[n] = object;
    ++n;
    return false;
  });
  if (e != AtomError::None) [[unlikely]] return e;
  *count = n;
  return AtomError::None;
}

AtomError find_voltage_object(const AmdAtomImage& image, uint8_t type, uint8_t mode, bool* found, AtomVoltageObject* object) {
  *found = false;
  *object = AtomVoltageObject();
  AtomVoltageObject match;
  bool hit = false;
  const AtomError e = walk_voltage_objects(image, [&](const AtomVoltageObject& candidate) {
    hit = candidate.type == type && candidate.mode == mode;
    if (hit) match = candidate;
    return hit;
  });
  if (e != AtomError::None) [[unlikely]] return e;
  *found = hit;
  if (hit) *object = match;
  return AtomError::None;
}

AtomError read_gpio_voltage_lut(const AmdAtomImage& image, const AtomVoltageObject& object, AtomGpioVoltageLut* lut) {
  *lut = AtomGpioVoltageLut();
  if (object.mode != kVoltageObjGpioLut) [[unlikely]] return AtomError::BadArgument;
  namespace g3 = legacy::ATOM_GPIO_VOLTAGE_OBJECT_V3;
  namespace g4 = fw::atom_gpio_voltage_object_v4;
  namespace e3 = legacy::VOLTAGE_LUT_ENTRY_V2;
  namespace e4 = fw::atom_voltage_gpio_map_lut;
  static_assert(g3::ucVoltageGpioCntlId.offset == g4::gpio_control_id.offset && g3::ucGpioEntryNum.offset == g4::gpio_entry_num.offset &&
                g3::ucPhaseDelay.offset == g4::phase_delay_us.offset && g3::ulGpioMaskVal.offset == g4::gpio_mask_val.offset &&
                g3::asVolGpioLut.offset == g4::voltage_gpio_lut.offset);
  static_assert(e3::kSize == e4::kSize && e3::ulVoltageId.offset == e4::voltage_gpio_reg_val.offset &&
                e3::usVoltageValue.offset == e4::voltage_level_mv.offset);
  const AtomTableReader o = object_reader(image, object);
  AtomGpioVoltageLut l;
  uint8_t count = 0;
  if (!o.u8(g3::ucVoltageGpioCntlId, &l.control_id) || !o.u8(g3::ucGpioEntryNum, &count) || !o.u8(g3::ucPhaseDelay, &l.phase_delay_us) ||
      !o.u32(g3::ulGpioMaskVal, &l.gpio_mask)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (count > kMaxGpioVoltageEntries) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = o.at(g3::asVolGpioLut.offset + i * e3::kSize);
    if (!e.u32(e3::ulVoltageId, &l.entries[i].gpio_pattern) || !e.u16(e3::usVoltageValue, &l.entries[i].mv)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
  }
  l.count = count;
  *lut = l;
  return AtomError::None;
}

bool gpio_lut_voltage(const AtomGpioVoltageLut& lut, uint32_t gpio_pattern, uint16_t* mv) {
  const uint32_t count = lut.count < kMaxGpioVoltageEntries ? lut.count : kMaxGpioVoltageEntries;
  for (uint32_t i = 0; i < count; ++i) {
    if (lut.entries[i].gpio_pattern == gpio_pattern) {
      *mv = lut.entries[i].mv;
      return true;
    }
  }
  return false;
}

AtomError read_svid2_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, AtomSvid2Voltage* svid2) {
  *svid2 = AtomSvid2Voltage();
  if (object.mode != kVoltageObjSvid2) [[unlikely]] return AtomError::BadArgument;
  const AtomTableReader o = object_reader(image, object);
  AtomSvid2Voltage s;
  bool ok;
  if (!object.atomfirmware) {
    namespace v3 = legacy::ATOM_SVID2_VOLTAGE_OBJECT_V3;
    ok = o.u16(v3::usLoadLine_PSI, &s.load_line_psi) && o.u8(v3::ucSVDGpioId, &s.svd_gpio_id) && o.u8(v3::ucSVCGpioId, &s.svc_gpio_id);
  } else {
    namespace v4 = fw::atom_svid2_voltage_object_v4;
    ok = o.u8(v4::loadline_psi1, &s.loadline_psi1) && o.u8(v4::psi0_l_vid_thresd, &s.psi0_l_vid_threshold) && o.u8(v4::psi0_enable, &s.psi0_enable) &&
         o.u8(v4::maxvstep, &s.max_vstep) && o.u8(v4::telemetry_offset, &s.telemetry_offset) && o.u8(v4::telemetry_gain, &s.telemetry_gain);
  }
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  *svid2 = s;
  return AtomError::None;
}

AtomError read_i2c_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, AtomI2cVoltage* i2c) {
  *i2c = AtomI2cVoltage();
  if (object.mode != kVoltageObjVrI2cInitSeq) [[unlikely]] return AtomError::BadArgument;
  namespace v3 = legacy::ATOM_I2C_VOLTAGE_OBJECT_V3;
  namespace v4 = fw::atom_i2c_voltage_object_v4;
  static_assert(v3::ucVoltageRegulatorId.offset == v4::regulator_id.offset && v3::ucVoltageControlI2cLine.offset == v4::i2c_id.offset &&
                v3::ucVoltageControlAddress.offset == v4::i2c_slave_addr.offset && v3::ucVoltageControlOffset.offset == v4::i2c_control_offset.offset &&
                v3::ucVoltageControlFlag.offset == v4::i2c_flag.offset && v3::asVolI2cLut.offset == v4::i2cdatalut.offset);
  static_assert(legacy::VOLTAGE_LUT_ENTRY::kSize == fw::atom_i2c_data_entry::kSize);
  const AtomTableReader o = object_reader(image, object);
  AtomI2cVoltage v;
  if (!o.u8(v3::ucVoltageRegulatorId, &v.regulator_id) || !o.u8(v3::ucVoltageControlI2cLine, &v.i2c_line) ||
      !o.u8(v3::ucVoltageControlAddress, &v.i2c_address) || !o.u8(v3::ucVoltageControlOffset, &v.control_offset) ||
      !o.u8(v3::ucVoltageControlFlag, &v.flag)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (object.atomfirmware && !o.u8(v4::i2c_speed, &v.speed)) [[unlikely]] return AtomError::TableMalformed;
  const uint32_t lut = v3::asVolI2cLut.offset;
  const uint32_t entries = o.remaining() > lut ? (o.remaining() - lut) / legacy::VOLTAGE_LUT_ENTRY::kSize : 0;
  if (entries > kMaxI2cVoltageEntries) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < entries; ++i) {
    const AtomTableReader e = o.at(lut + i * legacy::VOLTAGE_LUT_ENTRY::kSize);
    if (!e.u16(0, &v.entries[i].first) || !e.u16(2, &v.entries[i].second)) [[unlikely]] return AtomError::TableMalformed;
  }
  v.count = static_cast<uint8_t>(entries);
  *i2c = v;
  return AtomError::None;
}

AtomError read_leakage_voltage_lut(const AmdAtomImage& image, const AtomVoltageObject& object, AtomLeakageVoltageLut* lut) {
  *lut = AtomLeakageVoltageLut();
  if (!leakage_mode(object.mode) || object.atomfirmware) [[unlikely]] return AtomError::BadArgument;
  namespace v3 = legacy::ATOM_LEAKAGE_VOLTAGE_OBJECT_V3;
  namespace e = legacy::LEAKAGE_VOLTAGE_LUT_ENTRY_V2;
  const AtomTableReader o = object_reader(image, object);
  AtomLeakageVoltageLut l;
  uint8_t count = 0;
  if (!o.u8(v3::ucLeakageCntlId, &l.control_id) || !o.u8(v3::ucLeakageEntryNum, &count) || !o.u32(v3::ulMaxVoltageLevel, &l.max_voltage_level)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (count > kMaxLeakageEntries) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader r = o.at(v3::asLeakageIdLut.offset + i * e::kSize);
    if (!r.u16(e::usVoltageLevel, &l.entries[i].level) || !r.u16(e::usVoltageId, &l.entries[i].voltage_id) ||
        !r.u16(e::usLeakageId, &l.entries[i].leakage_id)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
  }
  l.count = count;
  *lut = l;
  return AtomError::None;
}

AtomError read_evv_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, AtomEvvVoltage* evv) {
  *evv = AtomEvvVoltage();
  if (object.mode != kVoltageObjEvv || object.atomfirmware) [[unlikely]] return AtomError::BadArgument;
  namespace v3 = legacy::ATOM_EVV_VOLTAGE_OBJECT_V3;
  namespace d = legacy::ATOM_EVV_DPM_INFO;
  static_assert(v3::asEvvDpmList.bytes == 8 * d::kSize);
  const AtomTableReader o = object_reader(image, object);
  AtomEvvVoltage v;
  for (uint32_t i = 0; i < 8; ++i) {
    const AtomTableReader r = o.at(v3::asEvvDpmList.offset + i * d::kSize);
    AtomEvvVoltage::Level& level = v.levels[i];
    if (!r.u32(d::ulDPMSclk, &level.sclk_10khz) || !r.u16(d::usVAdjOffset, &level.vadj_offset) || !r.u8(d::ucDPMTblVIndex, &level.table_index) ||
        !r.u8(d::ucDPMState, &level.dpm_state)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
  }
  *evv = v;
  return AtomError::None;
}

AtomError read_merged_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, uint8_t* merged_type) {
  *merged_type = 0;
  if (object.mode != kVoltageObjMergedPower) [[unlikely]] return AtomError::BadArgument;
  static_assert(legacy::ATOM_MERGED_VOLTAGE_OBJECT_V3::ucMergedVType.offset == fw::atom_merged_voltage_object_v4::merged_powerrail_type.offset);
  if (!object_reader(image, object).u8(legacy::ATOM_MERGED_VOLTAGE_OBJECT_V3::ucMergedVType, merged_type)) [[unlikely]] return AtomError::TableMalformed;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AtomError read_mc_register_table(const AmdAtomImage& image, uint32_t bios_scratch4, AtomMcRegisterTable* out) {
  out->module_index = 0;
  out->register_count = 0;
  out->range_count = 0;
  AtomTable table;
  if (const AtomError e = open_table(image, data::kVRAM_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 2 || table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  namespace vh = legacy::ATOM_VRAM_INFO_HEADER_V2_1;
  namespace blk = legacy::ATOM_INIT_REG_BLOCK;
  namespace idx = legacy::ATOM_INIT_REG_INDEX_FORMAT;
  constexpr uint8_t kAccessPlaceholder = 0x80;
  constexpr uint8_t kDataFromTable = 4, kDataEqualsPrevious = 0, kLowNibble = 0x0F;
  constexpr uint32_t kEndOfRegDataBlock = 0;
  static_assert(kAccessPlaceholder == legacy::ACCESS_PLACEHOLDER && kEndOfRegDataBlock == legacy::END_OF_REG_DATA_BLOCK);
  const AtomTableReader t(image, table);
  uint8_t modules = 0;
  uint16_t block_offset = 0;
  if (!t.u8(vh::ucNumOfVRAMModule, &modules) || !t.u16(vh::usMemClkPatchTblOffset, &block_offset)) [[unlikely]] return AtomError::TableMalformed;
  const uint8_t module = static_cast<uint8_t>((bios_scratch4 >> 16) & 0xFF);
  if (module >= modules) [[unlikely]] return AtomError::BadArgument;
  const AtomTableReader b = t.at(block_offset);
  if (block_offset == 0 || b.remaining() == 0) [[unlikely]] return AtomError::TableMalformed;
  uint16_t index_bytes = 0, data_bytes = 0;
  if (!b.u16(blk::usRegIndexTblSize, &index_bytes) || !b.u16(blk::usRegDataBlkSize, &data_bytes)) [[unlikely]] return AtomError::TableMalformed;
  // Registers: index-table size / 3 - 1 entries, fewer when one carries ACCESS_PLACEHOLDER; more than 32 makes the table invalid.
  const uint32_t listed = index_bytes / idx::kSize;
  const uint32_t limit = listed > 0 ? listed - 1 : 0;
  uint32_t registers = 0;
  for (uint32_t i = 0; i < limit; ++i) {
    const AtomTableReader r = b.at(blk::asRegIndexBuf.offset + i * idx::kSize);
    uint16_t reg = 0;
    uint8_t pre = 0;
    if (!r.u16(idx::usRegIndex, &reg) || !r.u8(idx::ucPreRegDataLength, &pre)) [[unlikely]] return AtomError::TableMalformed;
    if (pre & kAccessPlaceholder) break;
    if (registers >= kMaxMcRegisters) [[unlikely]] return AtomError::TableMalformed;
    out->registers[registers].index = reg;
    out->registers[registers].pre_reg_data = pre;
    ++registers;
  }
  out->register_count = static_cast<uint8_t>(registers);
  // Data blocks until the end marker. A block holds the range dword and at most one dword per register.
  if (data_bytes < 4) [[unlikely]] return AtomError::TableMalformed;
  uint32_t at = uint32_t{blk::asRegIndexBuf.offset} + index_bytes;
  uint32_t ranges = 0;
  for (;;) {
    const AtomTableReader d = b.at(at);
    uint32_t head = 0;
    if (!d.u32(0, &head)) [[unlikely]] return AtomError::TableMalformed;   // no end marker inside the table
    if (head == kEndOfRegDataBlock) break;
    if (!d.covers(0, data_bytes)) [[unlikely]] return AtomError::TableMalformed;
    if ((head >> 24) == module) {
      if (ranges >= kMaxMcRanges) [[unlikely]] return AtomError::TableMalformed;
      AtomMcRegisterTable::Range& range = out->ranges[ranges];
      range.max_mclk_10khz = head & 0x00FFFFFFu;
      const AtomTableReader block = d.first(data_bytes);
      uint32_t next = 4, previous = 0;
      for (uint32_t i = 0; i < registers; ++i) {
        const uint8_t kind = out->registers[i].pre_reg_data & kLowNibble;
        uint32_t value = 0;
        if (kind == kDataFromTable) {
          if (!block.u32(next, &value)) [[unlikely]] return AtomError::TableMalformed;
          next += 4;
        } else if (kind == kDataEqualsPrevious) {
          value = i == 0 ? 0 : previous;
        }
        range.values[i] = value;
        previous = value;
      }
      for (uint32_t i = registers; i < kMaxMcRegisters; ++i) range.values[i] = 0;
      ++ranges;
    }
    at += data_bytes;
  }
  out->range_count = static_cast<uint8_t>(ranges);
  out->module_index = module;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AtomError leakage_voltage(const AmdAtomImage& image, AtomLeakageRail rail, uint16_t virtual_id, uint16_t leakage_id, uint16_t* mv) {
  *mv = 0;
  AtomTable table;
  if (const AtomError e = open_table(image, data::kASIC_ProfilingInfo, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev == 1) return AtomError::None;   // no bins
  if (table.frev != 2 || table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  namespace p = legacy::ATOM_ASIC_PROFILING_INFO_V2_1;
  const AtomTableReader t(image, table);
  uint8_t bins = 0, columns = 0;
  uint16_t bin_array = 0, id_array = 0, level_array = 0;
  const bool vddc = rail == AtomLeakageRail::Vddc;
  if (!t.u8(p::ucLeakageBinNum, &bins) || !t.u16(p::usLeakageBinArrayOffset, &bin_array) ||
      !t.u8(vddc ? p::ucElbVDDC_Num : p::ucElbVDDCI_Num, &columns) ||
      !t.u16(vddc ? p::usElbVDDC_IdArrayOffset : p::usElbVDDCI_IdArrayOffset, &id_array) ||
      !t.u16(vddc ? p::usElbVDDC_LevelArrayOffset : p::usElbVDDCI_LevelArrayOffset, &level_array)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  uint32_t column = columns;
  for (uint32_t i = 0; i < columns; ++i) {
    uint16_t id = 0;
    if (!t.u16(id_array + 2 * i, &id)) [[unlikely]] return AtomError::TableMalformed;
    if (id == virtual_id) {
      column = i;
      break;
    }
  }
  if (column == columns) return AtomError::None;
  for (uint32_t j = 0; j < bins; ++j) {
    uint16_t bin = 0;
    if (!t.u16(bin_array + 2 * j, &bin)) [[unlikely]] return AtomError::TableMalformed;
    if (leakage_id <= bin) {
      uint16_t level = 0;
      if (!t.u16(level_array + 2 * (j * columns + column), &level)) [[unlikely]] return AtomError::TableMalformed;
      *mv = level;
      return AtomError::None;
    }
  }
  return AtomError::None;
}

AtomError vddc_range(const AmdAtomImage& image, AtomVddcRange* range) {
  *range = AtomVddcRange();
  AtomTable table;
  if (const AtomError e = open_table(image, data::kASIC_ProfilingInfo, &table); e != AtomError::None) [[unlikely]] return e;
  AtomField max{}, min{};
  AtomVddcUnit unit = AtomVddcUnit::Unspecified;
  if (table.frev == 3 && table.crev == 3) {
    max = legacy::ATOM_ASIC_PROFILING_INFO_V3_3::ulMaxVddc;
    min = legacy::ATOM_ASIC_PROFILING_INFO_V3_3::ulMinVddc;
    unit = AtomVddcUnit::QuarterMillivolt;
  } else if (table.frev == 3 && table.crev == 6) {
    max = legacy::ATOM_ASIC_PROFILING_INFO_V3_6::ulMaxVddc;
    min = legacy::ATOM_ASIC_PROFILING_INFO_V3_6::ulMinVddc;
    unit = AtomVddcUnit::HundredthMillivolt;
  } else if (table.frev == 4 && (table.crev == 1 || table.crev == 2)) {
    static_assert(fw::atom_asic_profiling_info_v4_1::maxvddc.offset == fw::atom_asic_profiling_info_v4_2::maxvddc.offset);
    max = fw::atom_asic_profiling_info_v4_1::maxvddc;
    min = fw::atom_asic_profiling_info_v4_1::minvddc;
  } else [[unlikely]] {
    return AtomError::BadRevision;
  }
  const AtomTableReader t(image, table);
  AtomVddcRange r;
  r.unit = unit;
  if (!t.u32(max, &r.max) || !t.u32(min, &r.min)) [[unlikely]] return AtomError::TableMalformed;
  *range = r;
  return AtomError::None;
}

}  // namespace hardware::amd_atom
