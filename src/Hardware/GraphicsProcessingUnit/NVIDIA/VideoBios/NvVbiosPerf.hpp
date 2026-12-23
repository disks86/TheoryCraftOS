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

// The performance-level tables of the NVIDIA video BIOS (docs/Hardware/Nvidia/VideoBios.PerfTables.md sections 1, 2, 7 - 12): where
// the BIT 'P' token points, the performance table, clock steps, boost limits, virtual P-states, the power budget, the current sensors and
// the GM107 P0260 list. Every table of an unknown version is refused (UnknownVersion), never guessed at; every field outside its entry or
// the image is reported, not read as 0.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

enum class NvVbiosTableStatus : uint8_t {
  Ok,
  Absent,           // no pointer, an unused entry (id 0xff), or an index the table does not have
  Truncated,        // the table or entry runs past the image
  UnknownVersion,   // a version the document does not describe: ignore the table
  Invalid,          // a header field breaks a rule (an entry too short for its fields, an index out of range ...)
};
const char* table_status_name(NvVbiosTableStatus status);

// --- BIT 'P' -----------------------------------------------------------------------------------------------------------------------------

// The ROM addresses the 'P' token (or BMP +0x94) gives. 0 = absent (a pointer of 0, or a field beyond the token's length).
struct NvVbiosPerfPointers {
  uint8_t token_version = 0;   // 1 or 2; 0 when the perf pointer came from the BMP (or nothing was found)
  bool perf_is_bmp = false;    // the perf table has the BMP header form
  uint32_t perf = 0, rammap = 0, timing = 0, thermal = 0, voltage = 0, vmap = 0, iccsense = 0, power_budget = 0, boost = 0, cstep = 0,
           vpstate = 0, fan = 0, p0260 = 0;
};
// From BIT 'P' version 1 or 2; without one, the BMP's perf pointer (minor 0x25 and later). `bit` or `bmp` may be nullptr. False when
// neither has the perf pointers.
[[nodiscard]] bool read_perf_pointers(const NvVbiosBit* bit, const NvVbiosBmp* bmp, NvVbiosPerfPointers* out);

// --- Performance table -------------------------------------------------------------------------------------------------------------------

struct NvVbiosPerfHeader {
  uint32_t table = 0;
  uint8_t version = 0;
  bool bmp_form = false;
  uint8_t header_length = 0, entry_count = 0, entry_length = 0, sub_count = 0, sub_size = 0;
  bool has_pwm_divisor = false;   // versions 0x20 - 0x3f with a header longer than 6 bytes
  uint16_t pwm_divisor = 0;
  uint32_t stride() const { return uint32_t{entry_length} + uint32_t{sub_count} * sub_size; }
};
[[nodiscard]] NvVbiosTableStatus parse_perf_header(const NvVbiosRom& rom, uint32_t table, bool bmp_form, NvVbiosPerfHeader* out);

enum class NvVbiosPcieSpeed : uint8_t { Unknown, Gen1, Gen2, Gen3 };   // 2.5, 5.0, 8.0 GT/s

struct NvVbiosPerfEntry {
  static constexpr uint32_t kMaxDomains = 16;
  uint32_t at = 0;
  uint8_t pstate = 0;
  bool has_voltage = false, has_fan = false;
  uint8_t voltage_id = 0, fan_duty = 0;
  // Clocks in kHz (0: the version or the entry does not give it).
  uint32_t core_khz = 0, shader_khz = 0, memory_khz = 0, vdec_khz = 0, display_khz = 0;
  uint16_t script = 0;                                // version 0x30: init script to run when entering the level
  NvVbiosPcieSpeed pcie = NvVbiosPcieSpeed::Unknown;  // version 0x40
  uint8_t domain_count = 0;                           // version 0x40: one sub-entry per clock domain (the domain's VBIOS index)
  bool domains_truncated = false;                     // more sub-entries than kMaxDomains
  uint32_t domain_khz[kMaxDomains] = {};
};
// Entry `index`. Absent for an unused entry (P-state id 0xff) or an index past the count. `chipset` (PMC_BOOT_0's chipset number) picks
// the memory clock scale of versions 0x21 - 0x24 (x 1000 on 0x49 and 0x4b, else x 2000).
[[nodiscard]] NvVbiosTableStatus read_perf_entry(const NvVbiosRom& rom, const NvVbiosPerfHeader& header, uint32_t index, uint32_t chipset,
                                                 NvVbiosPerfEntry* out);

// --- Clock step (cstep) table ------------------------------------------------------------------------------------------------------------

struct NvVbiosCstepHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0, extra_size = 0, extra_count = 0;
};
struct NvVbiosCstepEntry {
  uint8_t pstate = 0;          // u16 +0 bits 8:5
  uint8_t highest_extra = 0;   // byte +3
};
struct NvVbiosCstepExtra {
  uint32_t khz = 0;
  uint8_t voltage_id = 0;
};
[[nodiscard]] NvVbiosTableStatus parse_cstep_header(const NvVbiosRom& rom, uint32_t table, NvVbiosCstepHeader* out);
[[nodiscard]] NvVbiosTableStatus read_cstep_entry(const NvVbiosRom& rom, const NvVbiosCstepHeader& header, uint32_t index, NvVbiosCstepEntry* out);
// The first entry for `pstate`; Absent when none.
[[nodiscard]] NvVbiosTableStatus find_cstep_entry(const NvVbiosRom& rom, const NvVbiosCstepHeader& header, uint8_t pstate, uint32_t* index,
                                                  NvVbiosCstepEntry* out);
[[nodiscard]] NvVbiosTableStatus read_cstep_extra(const NvVbiosRom& rom, const NvVbiosCstepHeader& header, uint32_t index, NvVbiosCstepExtra* out);

// --- Boost table -------------------------------------------------------------------------------------------------------------------------

struct NvVbiosBoostHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, sub_size = 0, sub_count = 0, entry_count = 0;
};
struct NvVbiosBoostEntry {
  uint32_t at = 0;
  uint8_t pstate = 0;
  uint32_t min_khz = 0, max_khz = 0;
};
struct NvVbiosBoostSub {
  uint8_t domain = 0, percent = 0;
  uint32_t min_khz = 0, max_khz = 0;
};
[[nodiscard]] NvVbiosTableStatus parse_boost_header(const NvVbiosRom& rom, uint32_t table, NvVbiosBoostHeader* out);
[[nodiscard]] NvVbiosTableStatus find_boost_entry(const NvVbiosRom& rom, const NvVbiosBoostHeader& header, uint8_t pstate, NvVbiosBoostEntry* out);
[[nodiscard]] NvVbiosTableStatus find_boost_sub(const NvVbiosRom& rom, const NvVbiosBoostHeader& header, const NvVbiosBoostEntry& entry,
                                                uint8_t domain, NvVbiosBoostSub* out);
// Applies the boost limits of `pstate` to `khz` of clock `domain`: clamp to the entry's range, then (if a sub-entry names the domain)
// scale by its percentage when `adjust` (the reference scales only when adjusting, not when building P-states) and clamp to its range.
// Ok with the result in `out`; Absent (and `out` = `khz`) when the table has no entry for the P-state.
[[nodiscard]] NvVbiosTableStatus boost_clamp(const NvVbiosRom& rom, const NvVbiosBoostHeader& header, uint8_t pstate, uint8_t domain, uint32_t khz,
                                             bool adjust, uint32_t* out);

// --- Virtual P-state table ---------------------------------------------------------------------------------------------------------------

struct NvVbiosVpstateHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, sub_length = 0, sub_count = 0, entry_count = 0;
  uint8_t base_index = 0xff;           // header +0x11 (the specification's rated-TDP entry, its base clock; nouveau's "TDP"), 0xff none
  uint8_t nouveau_base_index = 0xff;   // header +0x0f (nouveau's "base"; the specification marks the byte reserved)
  uint8_t boost_index = 0xff;          // header +0x10 (header longer than 0x10)
  uint32_t stride() const { return uint32_t{entry_length} + uint32_t{sub_count} * sub_length; }
};
struct NvVbiosVpstateEntry {
  uint8_t pstate = 0;
  uint32_t graphics_khz = 0;   // u16 +5 in MHz
};
[[nodiscard]] NvVbiosTableStatus parse_vpstate_header(const NvVbiosRom& rom, uint32_t table, NvVbiosVpstateHeader* out);
[[nodiscard]] NvVbiosTableStatus read_vpstate_entry(const NvVbiosRom& rom, const NvVbiosVpstateHeader& header, uint32_t index,
                                                    NvVbiosVpstateEntry* out);
// The graphics clock of the entry named by `index` (one of the header's index fields); Absent for 0xff, Invalid past the count.
[[nodiscard]] NvVbiosTableStatus vpstate_clock(const NvVbiosRom& rom, const NvVbiosVpstateHeader& header, uint8_t index, uint32_t* khz);

// --- Power budget ------------------------------------------------------------------------------------------------------------------------

struct NvVbiosPowerBudgetHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  uint8_t cap_index = 0xff;   // +0x09 (0x20) / +0x0a (0x30)
};
struct NvVbiosPowerBudgetEntry {
  uint32_t min_uw = 0, average_uw = 0, max_uw = 0;   // units as nouveau assumes them (microwatts; see the status file's open gaps)
};
[[nodiscard]] NvVbiosTableStatus parse_power_budget(const NvVbiosRom& rom, uint32_t table, NvVbiosPowerBudgetHeader* out);
[[nodiscard]] NvVbiosTableStatus read_power_budget_entry(const NvVbiosRom& rom, const NvVbiosPowerBudgetHeader& header, uint32_t index,
                                                         NvVbiosPowerBudgetEntry* out);
// The cap entry: Absent for index 0xff, Invalid for an index at or past the count. Its average is the power cap, its max the critical power.
[[nodiscard]] NvVbiosTableStatus power_budget_cap(const NvVbiosRom& rom, const NvVbiosPowerBudgetHeader& header, NvVbiosPowerBudgetEntry* out);

// --- Current sensors (iccsense) ----------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kExtdevIna219 = 0x4c, kExtdevIna209 = 0x4d, kExtdevIna3221 = 0x4e;

struct NvVbiosIccsenseHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  bool has_init_script = false;   // version 0x20 with a header of at least 8 bytes: the GM107 graphics-init script (u32 at +4)
  uint32_t init_script = 0;
};
struct NvVbiosIccsenseShunt {
  uint8_t milliohm = 0;
  bool enabled = false;           // the flags byte's bit 6 clear
};
struct NvVbiosIccsenseRail {
  uint32_t at = 0;
  uint8_t mode = 0;               // only mode 1 rails are measured
  uint8_t extdev = 0;             // index into the external device table
  uint32_t resistors = 0;         // ROM address of the first shunt
  // Filled by decode_iccsense_shunts once the extdev's type is known.
  uint8_t shunt_count = 0;
  NvVbiosIccsenseShunt shunt[3];
  uint16_t config = 0;            // the value for the sensor's register 0 (big-endian on the I2C bus)
  bool measured() const { return mode == 1; }
};
[[nodiscard]] NvVbiosTableStatus parse_iccsense_header(const NvVbiosRom& rom, uint32_t table, NvVbiosIccsenseHeader* out);
[[nodiscard]] NvVbiosTableStatus read_iccsense_rail(const NvVbiosRom& rom, const NvVbiosIccsenseHeader& header, uint32_t index,
                                                    NvVbiosIccsenseRail* out);
// The shunts and the configuration word of a rail whose extdev has `extdev_type` (INA209 and INA219: one shunt; INA3221: three).
// UnknownVersion for another sensor type.
[[nodiscard]] NvVbiosTableStatus decode_iccsense_shunts(const NvVbiosRom& rom, const NvVbiosIccsenseHeader& header, uint8_t extdev_type,
                                                        NvVbiosIccsenseRail* rail);

struct NvVbiosCurrentSensorRegisters {
  uint8_t shunt_register = 0, shunt_shift = 0, bus_register = 0, bus_shift = 0;
  uint32_t lsb = 0;
};
// The registers of a sensor type and channel (INA3221: 0 - 2). False for anything else.
[[nodiscard]] bool current_sensor_registers(uint8_t extdev_type, uint32_t channel, NvVbiosCurrentSensorRegisters* out);
// Power in microwatts from the two 16-bit register values (as read, before the shifts). False for a shunt of 0 milliohm.
[[nodiscard]] bool current_sensor_power_uw(const NvVbiosCurrentSensorRegisters& registers, uint16_t shunt_value, uint16_t bus_value,
                                           uint8_t milliohm, uint64_t* microwatts);

// --- P0260 (GM107 graphics) --------------------------------------------------------------------------------------------------------------

struct NvVbiosP0260Header {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, extra_count = 0;
};
[[nodiscard]] NvVbiosTableStatus parse_p0260(const NvVbiosRom& rom, uint32_t table, NvVbiosP0260Header* out);
// Writes the list: for entry i (only the first five), its value to pair i's control register, then every extra entry to its data
// register. The whole table is read first: a table that runs past the image writes nothing.
[[nodiscard]] NvVbiosTableStatus apply_p0260(const NvVbiosRom& rom, const NvVbiosP0260Header& header, driver::IRegisterSpace& registers);

}  // namespace nv_vbios
}  // namespace hardware
