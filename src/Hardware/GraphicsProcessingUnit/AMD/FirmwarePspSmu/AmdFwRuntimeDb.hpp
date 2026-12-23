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

// The PSP runtime database of docs/Hardware/AMD/FirmwarePspSmu.md section 8.12: where it is in VRAM, its header and directory, the boot
// configuration and SCPM entries, and the decisions the driver takes from it at software init (SCPM handling, memory training).
//
// The database is written by the PSP into VRAM. The caller reads `kRuntimeDbBytes` from the offset runtime_db_location() gives (through its
// VRAM access) and hands the bytes here: they are untrusted input, parsed with ByteReader, every entry checked against the view.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

inline constexpr uint64_t kRuntimeDbFromTop = 0x100000;         // VRAM size - 1 MiB
inline constexpr uint64_t kRuntimeDbFromDiscovery = 0x10000;    // 15.0.3: the IP discovery table offset + 64 KiB
inline constexpr uint64_t kRuntimeDbBytes = 0x10000;            // the area the caller reads
inline constexpr uint16_t kRuntimeDbCookie = 0x0ED5, kRuntimeDbVersion = 0x0100;
inline constexpr uint32_t kRuntimeDbMaxEntries = 0x40;          // the entry count must be below this
inline constexpr uint32_t kRuntimeDbEntriesOffset = 8;          // header (4), count (2), 2 bytes of alignment (status file)
inline constexpr uint32_t kRuntimeDbEntryBytes = 8;             // {u32 type, u16 offset, u16 size}
// Boot configuration bits (entry type 5).
inline constexpr uint32_t kBootCfgGecc = 1u << 0, kBootCfgTwoStageDramTraining = 1u << 1;
inline constexpr uint16_t kBootCfgEntryBytes = 8, kScpmEntryBytes = 4;

enum class ScpmStatus : uint32_t { Disabled = 0, Enabled = 1, EnabledWithError = 2 };

// Where the database starts in VRAM. False: this chip has none (APUs; MP0 13.0.6, 13.0.12, 13.0.14, 13.0.15), or the offset would leave VRAM.
[[nodiscard]] bool runtime_db_location(IpVersion mp0, bool apu, uint64_t vram_bytes, uint64_t discovery_offset, uint64_t* offset);

enum class RuntimeDbError : uint8_t {
  None,
  NoDatabase,     // the cookie is not 0x0ED5 (or the view is too short for the header)
  BadVersion,     // not version 0x0100
  BadCount,       // 0x40 entries or more
  Truncated,      // the directory leaves the view
  NotFound,       // no entry of that type
  EntryTooSmall,  // the entry is smaller than its structure
  BadOffset,      // the entry leaves the view
};
const char* runtime_db_error_name(RuntimeDbError error);

struct RuntimeDbEntry {
  uint32_t type = 0;
  uint16_t offset = 0;   // bytes from the database start
  uint16_t size = 0;
};

struct RuntimeDb {
  ConstByteView bytes;
  uint32_t entry_count = 0;
  RuntimeDbEntry entries[kRuntimeDbMaxEntries];
};
// Header and directory. A parse that fails leaves `out` unchanged.
[[nodiscard]] RuntimeDbError parse_runtime_db(ConstByteView db, RuntimeDb* out);
// The body of the first entry of `type`, at least `minimum` bytes; the first matching entry decides (a too small one is an error).
[[nodiscard]] RuntimeDbError runtime_db_entry(const RuntimeDb& db, PspRuntimeEntry type, uint16_t minimum, ConstByteView* body);
[[nodiscard]] RuntimeDbError runtime_db_boot_config(const RuntimeDb& db, uint32_t* bitmask);
[[nodiscard]] RuntimeDbError runtime_db_scpm(const RuntimeDb& db, uint32_t* status);

// What software init takes from the database (8.12): SCPM handling on for any non-zero SCPM status; memory training (a cold-boot long
// training before the private buffer is allocated) when there is no valid boot-configuration entry or it has the two-stage training bit.
struct RuntimeDbDecision {
  bool scpm_enabled = false;
  uint32_t scpm_status = 0;
  bool boot_config_valid = false;
  uint32_t boot_config = 0;
  bool memory_training = false;
};
// `db` empty: no database could be read (runtime_db_location() was false): no SCPM, and training wanted, as for any missing database. The
// training itself applies only where section 8.11 does (a GDDR6 dGPU whose memory controller supports it): the caller combines the two.
RuntimeDbDecision runtime_db_decide(ConstByteView db);

}  // namespace hardware::amd_fw
