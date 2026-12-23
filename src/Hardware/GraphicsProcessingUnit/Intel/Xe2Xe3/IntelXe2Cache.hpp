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

// The page attribute table and the MOCS table of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 9.5, 9.6): the entries per
// graphics version (generated from the document: IntelXe2CacheTables.hpp), the special entries per GT and part, the programming of
// both GTs at start-up and after every reset, the indices the driver itself uses, and the checks applied to a PAT index that user
// space supplies with a bind (17).
//
// Programming: on the primary GT the PAT and MOCS registers are replicated (one multicast write each, 6.3); on the media GT they are
// plain registers at + 0x380000. The caller holds the GT's forcewake GT well.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"

namespace hardware::intel_xe2 {

// --- 9.5 PAT

inline constexpr uint32_t kPatEntries = 32;
inline constexpr uint32_t kPatIndexLow = 0x4800;    // entries 0 to 7
inline constexpr uint32_t kPatIndexHigh = 0x4848;   // entries 8 to 31
inline constexpr uint32_t kPatAts = 0x47FC;
inline constexpr uint32_t kPatPta = 0x4820;
inline constexpr uint32_t kPatTrPta = 0x48CC;

// Entry fields (9.5).
inline constexpr uint32_t kPatNoPromote = 1u << 10;
inline constexpr uint32_t kPatCompression = 1u << 9;
enum class L3Policy : uint8_t { WriteBack = 0, TransientDisplay = 1, TransientApplication = 2, Uncached = 3 };
enum class L4Policy : uint8_t { WriteBack = 0, WriteThrough = 1, Uncached = 3 };
enum class Coherency : uint8_t { None = 0, OneWay = 2, TwoWay = 3 };

constexpr uint32_t pat_value(uint32_t no_promote, uint32_t compression, uint32_t l3_class, uint32_t l3_policy, uint32_t l4_policy,
                             uint32_t coherency) {
  return ((no_promote & 1u) << 10) | ((compression & 1u) << 9) | ((l3_class & 3u) << 6) | ((l3_policy & 3u) << 4) |
         ((l4_policy & 3u) << 2) | (coherency & 3u);
}
constexpr uint32_t pat_register(uint32_t index) { return index < 8 ? kPatIndexLow + 4 * index : kPatIndexHigh + 4 * (index - 8); }
constexpr Coherency pat_coherency(uint32_t value) { return static_cast<Coherency>(value & 3u); }
constexpr L3Policy pat_l3_policy(uint32_t value) { return static_cast<L3Policy>((value >> 4) & 3u); }
constexpr bool pat_compressed(uint32_t value) { return (value & kPatCompression) != 0; }

struct Xe2PatTable {
  uint32_t count = 0;                  // entries accepted: 32, or 28 on graphics 20.01
  uint32_t value[kPatEntries] = {};    // reserved entries are 0
  bool listed[kPatEntries] = {};       // false for a reserved entry
  bool has_compression = true;         // false on 35.11
};
// The table of a graphics version (20.xx, 30.xx, 35.10 and later, 35.11). False for a version before 20.
[[nodiscard]] bool pat_table(uint16_t graphics_version, Xe2PatTable* out);

// The special entries of one GT (9.5). `write` false: the register is not written on that GT and part.
struct Xe2PatSpecial {
  bool write_ats = false, write_pta = false, write_tr_pta = false;
  uint32_t ats = 0, pta = 0, tr_pta = 0;
};
Xe2PatSpecial pat_special(uint16_t graphics_version, Gt gt, bool discrete);

// Programs every entry (0 for reserved ones, up to `count`), then the special entries, on one GT. False for an unsupported version.
[[nodiscard]] bool program_pat(IntelXe2Mmio& mmio, IntelXe2Steering& steering, Gt gt, uint16_t graphics_version, bool discrete);

// The indices the driver uses (9.5). `none` where the version has no such index.
inline constexpr uint8_t kNoPatIndex = 0xFF;
struct Xe2PatIndices {
  uint8_t uncached, write_through, write_back, uncached_compressed, write_back_compressed;
};
Xe2PatIndices pat_indices(uint16_t graphics_version);

// A PAT index user space supplied with a bind (9.5, 17).
enum class PatCheck : uint8_t {
  Ok,
  OutOfRange,           // not below the table's count (28 on 20.01)
  NoCoherencyCached,    // coherency "none" for a buffer the CPU maps cached
  CompressionRefused,   // a compressed entry on a device without flat CCS, or for a buffer created with the no-compression flag
};
[[nodiscard]] PatCheck check_user_pat_index(const Xe2PatTable& table, uint32_t index, bool cpu_cached, bool has_flat_ccs,
                                            bool no_compression_flag);

// --- 9.6 MOCS

inline constexpr uint32_t kMocsEntries = 16;
inline constexpr uint32_t kMocsBase = 0x4000;    // + 4n; the media GT's copy at 0x384000 + 4n
inline constexpr uint32_t kMocsIgnorePat = 1u << 8;

// The table of a platform (Crescent Island has its own).
const uint16_t (&mocs_table(Xe2Platform platform))[kMocsEntries];
// The driver-internal indices: uncached 3 and write-back 4 (Crescent Island 1 and 4).
struct Xe2MocsIndices {
  uint8_t uncached, write_back;
};
Xe2MocsIndices mocs_indices(Xe2Platform platform);
// The value a MOCS field holds for an index (the index shifted left by one; bit 0 is the protected-content bit).
constexpr uint32_t mocs_field(uint32_t index, bool protected_content) { return (index << 1) | (protected_content ? 1u : 0u); }
// The index Mesa uses on version 20 and later for every usage (9.6).
inline constexpr uint8_t kMesaMocsIndex = 1;

// Writes the sixteen entries on one GT.
void program_mocs(IntelXe2Steering& steering, Gt gt, Xe2Platform platform);

}  // namespace hardware::intel_xe2
