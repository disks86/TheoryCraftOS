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

// The voltage data tables (docs/Hardware/AMD/AtomBios.md 15.5, 15.6, 15.8):
//
//   - VoltageObjectInfo 3.1 (legacy) and voltageobject_info 4.1 (atomfirmware): the walk over variable-size objects, lookup by (type, mode),
//     and the decoders of GPIO LUT, I2C, SVID2, leakage LUT, EVV and merged objects;
//   - the memory controller register table of VRAM_Info 2.1 (15.6);
//   - ASIC_ProfilingInfo 2.1 leakage bins that turn a virtual voltage id into millivolts (15.8), and the VDDC range of the 3.3 / 3.6 / 4.x
//     revisions.
//
// The command tables that go with them (SetVoltage, GetVoltageInfo, ReadEfuseValue) are in AmdAtomPowerCommands.hpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.5 voltage objects

// Object modes (VOLTAGE_OBJ_*).
inline constexpr uint8_t kVoltageObjGpioLut = 0, kVoltageObjVrI2cInitSeq = 3, kVoltageObjPhaseLut = 4, kVoltageObjSvid2 = 7, kVoltageObjEvv = 8,
                         kVoltageObjMergedPower = 9, kVoltageObjPowerBoostLeakageLut = 0x10, kVoltageObjHighStateLeakageLut = 0x11,
                         kVoltageObjHigh1StateLeakageLut = 0x12;
// Voltage types (VOLTAGE_TYPE_*).
inline constexpr uint8_t kVoltageTypeVddc = 1, kVoltageTypeMvddc = 2, kVoltageTypeMvddq = 3, kVoltageTypeVddci = 4, kVoltageTypeVddgfx = 5;

// One object as the walk found it: its header and where it is (image offset of its header, size in bytes from its header).
struct AtomVoltageObject {
  uint8_t type = 0, mode = 0;
  uint16_t size = 0;
  uint32_t offset = 0;
  bool atomfirmware = false;   // voltageobject_info 4.1 layouts
};

// Every object of the table in order, at most `capacity`. The walk starts after the 4-byte header and stops at the end of the declared size;
// an object whose size is smaller than its header or that leaves the table is TableMalformed. *count is the number of objects in the table
// (more than `capacity` means the array was too small; the first `capacity` were filled). BadRevision for anything but 3.1 and 4.1.
[[nodiscard]] AtomError list_voltage_objects(const AmdAtomImage& image, AtomVoltageObject* objects, uint32_t capacity, uint32_t* count);
// The first object with this (type, mode). *found false when there is none.
[[nodiscard]] AtomError find_voltage_object(const AmdAtomImage& image, uint8_t type, uint8_t mode, bool* found, AtomVoltageObject* object);

// GPIO LUT (ATOM_GPIO_VOLTAGE_OBJECT_V3 / atom_gpio_voltage_object_v4).
inline constexpr uint32_t kMaxGpioVoltageEntries = 32;   // Linux rejects a larger LUT (15.5)
struct AtomGpioVoltageLut {
  uint8_t control_id = 0;   // GPIO control id (ucVoltageGpioCntlId / gpio_control_id)
  uint8_t phase_delay_us = 0;
  uint32_t gpio_mask = 0;
  uint8_t count = 0;
  struct Entry {
    uint32_t gpio_pattern = 0;   // the GPIO value that selects the voltage
    uint16_t mv = 0;
  } entries[kMaxGpioVoltageEntries];
};
// BadArgument for an object of another mode; TableMalformed for more than 32 entries or entries past the object.
[[nodiscard]] AtomError read_gpio_voltage_lut(const AmdAtomImage& image, const AtomVoltageObject& object, AtomGpioVoltageLut* lut);
// The voltage the GPIO pattern selects; false when no entry has it.
[[nodiscard]] bool gpio_lut_voltage(const AtomGpioVoltageLut& lut, uint32_t gpio_pattern, uint16_t* mv);

// SVID2 (ATOM_SVID2_VOLTAGE_OBJECT_V3 / atom_svid2_voltage_object_v4).
struct AtomSvid2Voltage {
  uint8_t svd_gpio_id = 0, svc_gpio_id = 0;      // 3.1
  uint16_t load_line_psi = 0;                    // 3.1 usLoadLine_PSI
  uint8_t loadline_psi1 = 0, psi0_l_vid_threshold = 0, psi0_enable = 0, max_vstep = 0, telemetry_offset = 0, telemetry_gain = 0;   // 4.1
};
[[nodiscard]] AtomError read_svid2_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, AtomSvid2Voltage* svid2);

// I2C regulator (ATOM_I2C_VOLTAGE_OBJECT_V3 / atom_i2c_voltage_object_v4). The entries fill the object after the fixed part: 3.1
// VOLTAGE_LUT_ENTRY (code, mV), 4.1 atom_i2c_data_entry (register index, data). The count comes from the object's size.
inline constexpr uint32_t kMaxI2cVoltageEntries = 64;
struct AtomI2cVoltage {
  uint8_t regulator_id = 0, i2c_line = 0, i2c_address = 0, control_offset = 0, flag = 0, speed = 0;   // speed: 4.1 only
  uint8_t count = 0;
  struct Entry {
    uint16_t first = 0;    // 3.1 voltage code / 4.1 register index
    uint16_t second = 0;   // 3.1 voltage in mV / 4.1 register data
  } entries[kMaxI2cVoltageEntries];
};
[[nodiscard]] AtomError read_i2c_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, AtomI2cVoltage* i2c);

// Leakage LUT (ATOM_LEAKAGE_VOLTAGE_OBJECT_V3, modes 0x10-0x12).
inline constexpr uint32_t kMaxLeakageEntries = 64;
struct AtomLeakageVoltageLut {
  uint8_t control_id = 0;
  uint32_t max_voltage_level = 0;
  uint8_t count = 0;
  struct Entry {
    uint16_t level = 0, voltage_id = 0, leakage_id = 0;
  } entries[kMaxLeakageEntries];
};
[[nodiscard]] AtomError read_leakage_voltage_lut(const AmdAtomImage& image, const AtomVoltageObject& object, AtomLeakageVoltageLut* lut);

// EVV object (ATOM_EVV_VOLTAGE_OBJECT_V3): eight ATOM_EVV_DPM_INFO entries.
struct AtomEvvVoltage {
  struct Level {
    uint32_t sclk_10khz = 0;
    uint16_t vadj_offset = 0;
    uint8_t table_index = 0, dpm_state = 0;
  } levels[8];
};
[[nodiscard]] AtomError read_evv_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, AtomEvvVoltage* evv);

// Merged power rail (ATOM_MERGED_VOLTAGE_OBJECT_V3 / atom_merged_voltage_object_v4): the voltage type this rail is merged with.
[[nodiscard]] AtomError read_merged_voltage(const AmdAtomImage& image, const AtomVoltageObject& object, uint8_t* merged_type);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.6 memory controller register table (VRAM_Info 2.1)

inline constexpr uint32_t kMaxMcRegisters = 32;   // VBIOS_MC_REGISTER_ARRAY_SIZE
inline constexpr uint32_t kMaxMcRanges = 20;      // VBIOS_MAX_AC_TIMING_ENTRIES
struct AtomMcRegisterTable {
  uint8_t module_index = 0;
  uint8_t register_count = 0;
  struct Register {
    uint16_t index = 0;          // usRegIndex (dword register index)
    uint8_t pre_reg_data = 0;    // ucPreRegDataLength: low nibble 4 DATA_FROM_TABLE, 0 DATA_EQU_PREV
  } registers[kMaxMcRegisters];
  uint8_t range_count = 0;
  struct Range {
    uint32_t max_mclk_10khz = 0;
    uint32_t values[kMaxMcRegisters] = {};
  } ranges[kMaxMcRanges];
};
// Reads the table for the module BIOS_SCRATCH_4 bits 23:16 selects. BadRevision unless VRAM_Info is 2.1; BadArgument when the module index is
// not below ucNumOfVRAMModule; TableMalformed for more than 32 registers, more than 20 ranges for the module, a missing end marker, or anything
// past the table. The structure is about 2.7 KB: keep it off small stacks.
[[nodiscard]] AtomError read_mc_register_table(const AmdAtomImage& image, uint32_t bios_scratch4, AtomMcRegisterTable* table);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.8 ASIC_ProfilingInfo

inline constexpr uint16_t kVirtualVoltageIdFirst = 0xFF01;   // ATOM_VIRTUAL_VOLTAGE_ID0
inline constexpr uint16_t kVirtualVoltageIdLast = 0xFF08;    // ATOM_VIRTUAL_VOLTAGE_ID7
constexpr bool is_virtual_voltage_id(uint16_t value) { return value >= kVirtualVoltageIdFirst && value <= kVirtualVoltageIdLast; }

enum class AtomLeakageRail : uint8_t { Vddc, Vddci };
// Leakage bins (ASIC_ProfilingInfo 2.1): the voltage for virtual id `virtual_id` on a die with `leakage_id`. *mv is 0 when nothing matches
// (the caller keeps the id unresolved). A frev 1 table has no bins (*mv 0, None); other revisions than 1.x and 2.1 are BadRevision; arrays
// past the table are TableMalformed.
[[nodiscard]] AtomError leakage_voltage(const AmdAtomImage& image, AtomLeakageRail rail, uint16_t virtual_id, uint16_t leakage_id, uint16_t* mv);

// The VDDC range of the AVFS revisions: 3.3 (0.25 mV units), 3.6 (0.01 mV units), 4.1 / 4.2 maxvddc / minvddc (the document gives no
// unit: reported raw). BadRevision for the other revisions.
enum class AtomVddcUnit : uint8_t { QuarterMillivolt, HundredthMillivolt, Unspecified };
struct AtomVddcRange {
  uint32_t max = 0, min = 0;
  AtomVddcUnit unit = AtomVddcUnit::Unspecified;
};
[[nodiscard]] AtomError vddc_range(const AmdAtomImage& image, AtomVddcRange* range);

}  // namespace hardware::amd_atom
