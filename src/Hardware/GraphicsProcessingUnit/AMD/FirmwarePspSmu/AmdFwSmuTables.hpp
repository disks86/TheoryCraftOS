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

// The swsmu driver tables of docs/Hardware/AMD/FirmwarePspSmu.md section 6.8 and the table companions, over the generated
// AmdFwSmuTableLayouts.hpp:
//   - the table list of a back end (size, whether only VRAM is accepted) and the size check of a transfer;
//   - the driver-interface version check of 7.3 step 3;
//   - the driver-table plan of 6.8 (one buffer as large as the largest table, VRAM when any table needs it; the separate tool table);
//   - fields by their header name ("SmuMetrics.AvgTemperature[1]"), read and written little-endian with bounds and range checks;
//   - the metrics table cache: re-read at most once per millisecond unless forced (6.8 step 4).
// The generated tables are only included by AmdFwSmuTables.cpp.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_fw {

enum class SmuTableSize : uint8_t { Fixed, Tool, Variable, Undocumented };
struct SmuTableInfo {
  uint32_t bytes = 0;      // 0 unless Fixed or Tool
  SmuTableSize size = SmuTableSize::Fixed;
  bool vram_only = true;
  uint16_t type = 0xFFFF;  // the structure that sizes it (for field lookups), 0xFFFF if none
};

// The firmware-interface header a back end's tables come from, or nullptr when the companions list no tables for it.
const char* swsmu_interface_header(swsmu::Backend backend);
// False: the back end's table list has no such table.
[[nodiscard]] bool swsmu_table(swsmu::Backend backend, swsmu::Table table, SmuTableInfo* out);
// The combo power-play table (13.0.0, 13.0.7, 14.0.2: 0x4000 bytes). False where the back end has none.
[[nodiscard]] bool swsmu_combo_pptable(swsmu::Backend backend, uint32_t* bytes);

// 7.3 step 3: GetDriverIfVersion against the version the layouts were written for.
enum class IfVersionCheck : uint8_t { Match, Mismatch, Unknown /* the companion gives no version constant for this interface */ };
IfVersionCheck check_driver_if_version(swsmu::Backend backend, uint32_t firmware_version);

// 6.8: a table transfer of `bytes` must be exactly the table's size for a Fixed table; a Variable or Undocumented one must fit the
// driver table. NotSupported: no such table on this back end; InvalidArgument: a size that does not match.
[[nodiscard]] SmuStatus check_table_transfer(swsmu::Backend backend, swsmu::Table table, uint64_t bytes, uint64_t driver_table_bytes);

struct DriverTablePlan {
  uint64_t bytes = 0;                 // page rounded
  Placement placement = Placement::Vram;
  bool has_tool_table = false;
  uint64_t tool_bytes = 0;
  bool runtime_sized = false;         // a table of the back end is sized at run time: `runtime_bytes` was folded in
};
inline constexpr uint64_t kDriverTableAlignment = 4096;
// 6.8: one driver table, page aligned, as large as the largest table (the tool table excluded); in VRAM if any table of the chip, the
// tool table included, accepts only VRAM, otherwise VRAM or GTT. The 13.0.6-class APU has no tool table. `runtime_bytes` is the largest
// table sized at run time (the power-play table, a firmware-reported metrics size); a back end with such tables and `runtime_bytes` 0 is
// refused (false), as is a back end the companions do not describe.
[[nodiscard]] bool driver_table_plan(swsmu::Backend backend, bool apu, uint64_t runtime_bytes, DriverTablePlan* out);

// --- fields
enum class SmuFieldKind : uint8_t { U8, I8, U16, I16, U32, I32, U64, I64, F32, Struct };
struct SmuField {
  uint32_t offset = 0;          // bytes from the start of the table
  uint32_t element_bytes = 0;
  uint32_t elements = 1;        // elements from `offset` to the end of the array (1 for a scalar or an indexed element)
  SmuFieldKind kind = SmuFieldKind::U32;
  uint8_t bit_low = 0, bit_width = 0;
  uint16_t type = 0xFFFF;       // the structure, for kind Struct
};
// `path` is a dotted chain of the header's field names with up to three indices each, for example "SmuMetrics.AvgTemperature[1]" or
// "SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask". An index is checked against the array length. False: no such field.
[[nodiscard]] bool swsmu_table_field(swsmu::Backend backend, swsmu::Table table, StringView path, SmuField* out);
// The same lookup in a layout named by its firmware-interface header file and structure name (the generated kNamedLayouts: the 13.0.6-class
// and 15.0.8 metrics versions, Van Gogh's legacy metrics), with the layout's size. False: no such layout or field.
[[nodiscard]] bool swsmu_layout_field(StringView header, StringView layout, StringView path, SmuField* out);
[[nodiscard]] bool swsmu_layout_bytes(StringView header, StringView layout, uint32_t* bytes);
// A field's element: signed kinds sign-extended, F32 as its raw bits, a bit field extracted. False: out of `table`, or a structure.
[[nodiscard]] bool read_field(ConstByteView table, const SmuField& field, int64_t* value);
// Writes an element (or a bit field, read-modify-write). False: out of `table`, a structure, or `value` out of the field's range.
[[nodiscard]] bool write_field(ByteView table, const SmuField& field, int64_t value);

// --- 7.6: the powerplay managers (Vega 10, Vega 12, Vega 20, Raven). Each table has its own buffer; `number` is the TABLE_* value of the
// transfer argument; PMSTATUSLOG is the tool buffer (SetToolsDramAddr), not transferred.
enum class PowerplayChip : uint8_t { Vega10, Vega12, Vega20, Raven };
inline constexpr uint32_t kPowerplayChipCount = 4;
struct PowerplayTableInfo {
  swsmu::Table table = swsmu::Table::Count;
  uint16_t number = 0;
  uint32_t bytes = 0;
  bool tool = false;
  bool vram_only = true;   // false: VRAM or GTT (Raven)
  uint16_t type = 0xFFFF;
};
// The chip's buffers in the order of section 7.6.
uint32_t powerplay_table_count(PowerplayChip chip);
[[nodiscard]] bool powerplay_table_at(PowerplayChip chip, uint32_t index, PowerplayTableInfo* out);
// False: the chip allocates no buffer for that table.
[[nodiscard]] bool powerplay_table(PowerplayChip chip, swsmu::Table table, PowerplayTableInfo* out);
// The interface header's driver-interface version (Vega 10 0xE, Vega 12 0x10, Raven 6). False: the companion gives none (Vega 20).
[[nodiscard]] bool powerplay_driver_if_version(PowerplayChip chip, uint32_t* version);
const char* powerplay_interface_header(PowerplayChip chip);
// A field of a powerplay table by its header path, as swsmu_table_field().
[[nodiscard]] bool powerplay_table_field(PowerplayChip chip, swsmu::Table table, StringView path, SmuField* out);

// --- 6.8 step 4: the metrics table is re-read at most once per millisecond unless forced.
class SmuMetricsCache {
 public:
  static constexpr uint64_t kIntervalUs = 1000;
  explicit SmuMetricsCache(driver::ITimeSource& time) : time_(time) {}

  // Copies SMU_METRICS through the driver table into `cache` (the caller's copy, the table's size), unless the copy is younger than 1 ms
  // and `force` is false. `refreshed` says whether a transfer was made.
  [[nodiscard]] SmuStatus read(SwsmuMailbox& mailbox, IAmdFwDevice& device, ConstByteView driver_table, ByteView cache, bool force,
                               bool* refreshed);
  void invalidate() { valid_ = false; }

 private:
  driver::ITimeSource& time_;
  uint64_t last_us_ = 0;
  bool valid_ = false;
};

}  // namespace hardware::amd_fw
