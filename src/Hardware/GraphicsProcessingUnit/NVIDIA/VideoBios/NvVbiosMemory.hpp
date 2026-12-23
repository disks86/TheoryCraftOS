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

// The memory tables of the NVIDIA video BIOS (docs/Hardware/Nvidia/VideoBios.PerfTables.md sections 1 "BIT 'M'" and 13; VideoBios.md
// section 9): the BIT 'M' token, the RAM configuration index ("ramcfg"), the memory information table (M0203), the training pattern
// tables (M0205, M0209) with the GK104 GDDR5 pattern upload, the memory clock map (rammap 0x10 / 0x11) with its per-configuration
// sub-entries, the per-configuration data of version 0x3x perf entries, the GK104 rammap scripts and the memory timing table (0x10, 0x20).
//
// Most rammap, ramcfg and timing fields have no known meaning: the document names them by offset and mask, and the unit keeps the bytes
// of each entry so that a family unit can take any of them with bits(); the fields that have a name get an accessor. Nothing here is
// synchronized: the tables are read-only and the register sequences run while the caller owns the memory controller.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

// --- BIT 'M' -----------------------------------------------------------------------------------------------------------------------------

struct NvVbiosMemoryToken {
  uint8_t version = 0;           // 1 or 2
  uint16_t length = 0;
  uint8_t ramcfg_count = 0;      // "memory strap data count": values per row of the XMEMSEL opcodes (v1 +2, v2 +0)
  uint16_t strap_xlat = 0;       // 16-byte strap -> ramcfg table (v1 +3, v2 +1); 0 = none
  // Version 2 (0 = absent, also beyond the token's length).
  uint16_t m0203 = 0;            // +3 (length >= 5): memory information table
  uint32_t m0205 = 0;            // +5 (length >= 9)
  uint32_t m0209 = 0;            // +9 (length >= 13)
  uint32_t partition_info = 0;   // +0x0d (length >= 0x11)
  uint32_t script_list = 0;      // +0x11 (length >= 0x15): u32 pointers to framebuffer devinit scripts
  // Version 1 (deprecated): +0 memory reset script, then data VREF on, DQS on, DLCELL on and DLCELL off scripts at +5, +7, +9, +0x0b.
  uint16_t reset_script = 0, vref_on_script = 0, dqs_on_script = 0, dlcell_on_script = 0, dlcell_off_script = 0;
  // The M0203 lookup of the ramcfg rule needs version 2 with a length of 7 or more.
  bool m0203_lookup() const { return version == 2 && length >= 7 && m0203 != 0; }
};
// Absent without a non-NOP 'M' token; UnknownVersion for another version; Invalid for a token too short for its count and table
// (version 1 below 5 bytes, version 2 below 3).
[[nodiscard]] NvVbiosTableStatus read_memory_token(const NvVbiosBit& bit, NvVbiosMemoryToken* out);

// --- M0203 (memory information table) ----------------------------------------------------------------------------------------------------

inline constexpr uint8_t kMemoryDdr2 = 0x0, kMemoryDdr3 = 0x1, kMemoryGddr3 = 0x2, kMemoryGddr5 = 0x3, kMemoryHbm2 = 0x6,
                         kMemoryGddr5x = 0x8, kMemoryGddr6 = 0x9, kMemorySkip = 0xf;

struct NvVbiosM0203Header {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  uint8_t type = 0;              // +4: 0 = RAM configuration
  bool has_pointer = false;      // header of 7 bytes or more
  uint16_t pointer = 0;          // +5: read, meaning unknown
};
struct NvVbiosM0203Entry {
  uint8_t index = 0;
  uint8_t memory_type = 0;       // byte 0 bits 3:0 (kMemory*)
  uint8_t strap = 0;             // byte 0 bits 7:4
  uint8_t group = 0;             // byte 1 bits 3:0: the ramcfg index
  bool skip() const { return memory_type == kMemorySkip; }
};
[[nodiscard]] NvVbiosTableStatus parse_m0203(const NvVbiosRom& rom, uint32_t table, NvVbiosM0203Header* out);
[[nodiscard]] NvVbiosTableStatus read_m0203_entry(const NvVbiosRom& rom, const NvVbiosM0203Header& header, uint8_t index, NvVbiosM0203Entry* out);
// The first entry (skip entries passed over) whose strap equals `strap`. Absent when none.
[[nodiscard]] NvVbiosTableStatus find_m0203_entry(const NvVbiosRom& rom, const NvVbiosM0203Header& header, uint8_t strap, NvVbiosM0203Entry* out);

// --- RAM configuration index -------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kMemoryStrapRegister = 0x101000;   // PEXTDEV_BOOT_0, bits 5:2

struct NvVbiosRamcfg {
  enum class Source : uint8_t { M0203, Translation, Strap };
  Source source = Source::Strap;
  uint8_t strap = 0;             // PEXTDEV_BOOT_0 bits 5:2
  uint8_t index = 0;             // the ramcfg index
  uint8_t count = 0;             // the 'M' count byte (rows of the XMEMSEL opcodes); 0 without a token
  bool has_memory_type = false;  // the M0203 entry gave the memory type
  uint8_t memory_type = 0;
};
// The rule of section 13: M0203 group, else the strap translation table, else the strap itself. `token` may be nullptr (no 'M'). A
// truncated or invalid M0203 or translation table is reported, not passed over.
[[nodiscard]] NvVbiosTableStatus ramcfg_index(const NvVbiosRom& rom, const NvVbiosMemoryToken* token, uint32_t pextdev_boot0,
                                              NvVbiosRamcfg* out);

// --- M0205 / M0209 (training patterns) ---------------------------------------------------------------------------------------------------

struct NvVbiosM0205Header {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, sub_size = 0, sub_count = 0, entry_count = 0;
  bool has_frequency = false;    // header of 8 bytes or more
  uint16_t frequency = 0;        // +6, use unknown
  uint32_t stride() const { return uint32_t{entry_length} + uint32_t{sub_count} * sub_size; }
};
struct NvVbiosM0205Entry {
  uint8_t index = 0;
  uint8_t type = 0;              // byte 0 bits 3:0
  uint8_t m0209_entry = 0;       // byte 0 of the sub-entry of the ramcfg asked for
};
[[nodiscard]] NvVbiosTableStatus parse_m0205(const NvVbiosRom& rom, uint32_t table, NvVbiosM0205Header* out);
// Entry `index` with the sub-entry of `ramcfg` (Invalid when the table has no sub-entry for it).
[[nodiscard]] NvVbiosTableStatus read_m0205_entry(const NvVbiosRom& rom, const NvVbiosM0205Header& header, uint8_t index, uint8_t ramcfg,
                                                  NvVbiosM0205Entry* out);

struct NvVbiosM0209Header {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, sub_size = 0, entry_count = 0;
  uint32_t stride() const { return uint32_t{entry_length} + sub_size; }
};
struct NvVbiosM0209Entry {
  uint8_t index = 0;
  uint32_t sub = 0;              // ROM address of the bit-packed values
  uint8_t sub_size = 0;
  uint8_t bits = 0;              // +0 bits 5:0
  bool v00_40 = false;           // +0 bit 6
  uint8_t modulo = 0;            // +1
  bool v02_40 = false;           // +2 bit 6
  uint8_t remap = 0;             // +2 bits 2:0: 1 = direct, 2 = index entry v03
  uint8_t v03 = 0;               // +3
};
[[nodiscard]] NvVbiosTableStatus parse_m0209(const NvVbiosRom& rom, uint32_t table, NvVbiosM0209Header* out);
[[nodiscard]] NvVbiosTableStatus read_m0209_entry(const NvVbiosRom& rom, const NvVbiosM0209Header& header, uint8_t index, NvVbiosM0209Entry* out);
// Value `i` (0 - 511) of an entry: bits `(i % modulo) * bits` onwards of the packed array. Invalid for a modulo of 0, a width of 0 or
// above 25 bits (the document's u32 read shifted by up to 7 bits cannot hold more), or bits beyond the sub-entry.
[[nodiscard]] NvVbiosTableStatus m0209_value(const NvVbiosRom& rom, const NvVbiosM0209Entry& entry, uint32_t i, uint32_t* out);

inline constexpr uint32_t kGk104TrainIndex = 0x10f968, kGk104TrainData = 0x10f920, kGk104TrainData2 = 0x10f918,
                          kGk104TrainPattern = 0x10f900;
inline constexpr uint32_t kGk104TrainingSlots = 0x3d3;   // slots 0, 1, 4, 6, 7, 8, 9
// The GK104 GDDR5 training-pattern upload (section 13): gathers the slots from M0205 / M0209 for `ramcfg`, checks every value of every
// slot, and only then writes the pattern registers. Absent without an M0205 or M0209 table; Invalid when a slot is missing, a remap mode
// is neither 1 nor 2, or a value cannot be decoded. Nothing is written unless the whole pattern is good.
[[nodiscard]] NvVbiosTableStatus gk104_upload_training(const NvVbiosRom& rom, const NvVbiosMemoryToken& token, uint8_t ramcfg,
                                                       driver::IRegisterSpace& bar0);

// --- Memory clock map (rammap) -----------------------------------------------------------------------------------------------------------

struct NvVbiosRammapHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, sub_size = 0, sub_count = 0, entry_count = 0;
  bool has_scripts = false;      // header of 0x15 bytes or more: GK104 rammap scripts
  uint32_t script_list = 0;      // +0x10: u32 script pointers
  uint8_t script_count = 0;      // +0x14
  uint32_t stride() const { return uint32_t{entry_length} + uint32_t{sub_count} * sub_size; }
};
[[nodiscard]] NvVbiosTableStatus parse_rammap(const NvVbiosRom& rom, uint32_t table, NvVbiosRammapHeader* out);

// The bytes of one entry, with offset_mask access for the fields that have no name.
template <uint32_t kBytes>
struct NvVbiosRawEntry {
  uint32_t at = 0;
  uint8_t length = 0;            // bytes the entry has (only the first kBytes are kept)
  uint8_t bytes[kBytes] = {};
  bool has(uint32_t offset) const { return offset < length && offset < kBytes; }
  uint8_t byte(uint32_t offset) const { return has(offset) ? bytes[offset] : 0; }
  // (byte(offset) & mask) >> (lowest bit of mask): the document's "offset_mask" fields. 0 for a byte the entry lacks.
  uint8_t bits(uint32_t offset, uint8_t mask) const {
    return mask == 0 ? 0 : static_cast<uint8_t>((byte(offset) & mask) >> __builtin_ctz(mask));
  }
  uint32_t u32(uint32_t offset) const {
    return offset > 0xffffffffu - 3 ? 0
                                    : uint32_t{byte(offset)} | uint32_t{byte(offset + 1)} << 8 | uint32_t{byte(offset + 2)} << 16 |
                                          uint32_t{byte(offset + 3)} << 24;
  }
};

struct NvVbiosRammapEntry : NvVbiosRawEntry<0x20> {
  uint8_t version = 0;
  uint8_t index = 0;
  uint16_t min_mhz = 0, max_mhz = 0;   // version 0x11: bits 13:0 (the specification's reserved bits 15:14 cleared)
  // Version 0x11 "read/write config 0" (+0x09, specification names) and the flags nouveau reads.
  uint32_t config0() const { return u32(0x09); }
  uint32_t config1() const { return u32(0x0d); }
};
[[nodiscard]] NvVbiosTableStatus read_rammap_entry(const NvVbiosRom& rom, const NvVbiosRammapHeader& header, uint8_t index,
                                                   NvVbiosRammapEntry* out);
// The first entry with min <= mhz <= max. Absent when none.
[[nodiscard]] NvVbiosTableStatus find_rammap_entry(const NvVbiosRom& rom, const NvVbiosRammapHeader& header, uint32_t mhz,
                                                   NvVbiosRammapEntry* out);

// Per-configuration data: a rammap sub-entry (0x10, 0x11) or the sub-entry of a version 0x3x perf entry.
struct NvVbiosRamcfgEntry : NvVbiosRawEntry<0x20> {
  enum class Source : uint8_t { Rammap10, Rammap11, Perf3x };
  Source source = Source::Rammap11;
  // Perf 0x3x only: the entry's +0x16 and +0x17 bytes that act as rammap flags (bits 5, 6 and bit 1).
  bool has_perf_flags = false;
  uint8_t perf_16 = 0, perf_17 = 0;

  uint8_t timing_index() const;   // 0x10 +1, 0x11 +0, perf +1
  bool dll_off() const;           // 0x10 +2 bit 6, 0x11 +1 bit 5, perf +3 bit 2
  // FBVDDQ (raise the memory voltage): 0x10 +4 bit 3, perf +3 bit 7. False for 0x11, which has no such field.
  bool fbvddq() const;
  bool has_fbvddq() const { return source != Source::Rammap11; }
  // Version 0x11 fields the memory clock table specification names.
  bool alignment_pin() const { return source == Source::Rammap11 && (byte(0x01) & 0x80) != 0; }
  bool gddr5_mrs7() const { return source == Source::Rammap11 && (byte(0x08) & 0x80) != 0; }
  bool gddr5x_vrefc_50() const { return source == Source::Rammap11 && (byte(0x0a) & 0x40) != 0; }
};
// The sub-entry of `ramcfg` of rammap entry `entry`. Invalid when the table has fewer sub-entries.
[[nodiscard]] NvVbiosTableStatus read_rammap_ramcfg(const NvVbiosRom& rom, const NvVbiosRammapHeader& header, const NvVbiosRammapEntry& entry,
                                                    uint8_t ramcfg, NvVbiosRamcfgEntry* out);
// The ramcfg of a version 0x30 - 0x3f perf entry: its sub-entry `ramcfg`, which must be at least 11 bytes long. UnknownVersion for another
// perf version; Invalid without such a sub-entry.
[[nodiscard]] NvVbiosTableStatus read_perf_ramcfg(const NvVbiosRom& rom, const NvVbiosPerfHeader& perf, uint32_t entry_index, uint8_t ramcfg,
                                                  NvVbiosRamcfgEntry* out);

// Runs one devinit script for the memory code (the interpreter implements it).
class INvVbiosScriptCall {
 public:
  [[nodiscard]] virtual bool run_script_at(uint32_t address) = 0;
 protected:
  INvVbiosScriptCall() = default;
  INvVbiosScriptCall(const INvVbiosScriptCall&) = default;
  INvVbiosScriptCall& operator=(const INvVbiosScriptCall&) = default;
  ~INvVbiosScriptCall() = default;
};

inline constexpr uint32_t kGk104RamcfgField = 0x10f65c, kGk104RammapDone0 = 0x10f584, kGk104RammapDone1 = 0x10ecc0,
                          kGk104RammapDone2 = 0x10f160;
// The GK104 rammap scripts (section 13): for every script other than the current RAM configuration field (0x10f65c bits 7:4), select it in
// that field and run it; restore the field; then the three closing writes. Absent when the header carries no scripts. A script that fails
// stops the sequence (the field is still restored) and gives Invalid; a pointer list outside the image gives Truncated and more than 16
// scripts (the field is 4 bits) Invalid, both before anything runs.
[[nodiscard]] NvVbiosTableStatus gk104_run_rammap_scripts(const NvVbiosRom& rom, const NvVbiosRammapHeader& header, driver::IRegisterSpace& bar0,
                                                          INvVbiosScriptCall& scripts);

// --- Memory timing table -----------------------------------------------------------------------------------------------------------------

struct NvVbiosTimingHeader {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0, sub_count = 0, sub_size = 0;
  uint32_t stride() const { return uint32_t{entry_length} + uint32_t{sub_count} * sub_size; }
};
[[nodiscard]] NvVbiosTableStatus parse_timing(const NvVbiosRom& rom, uint32_t table, NvVbiosTimingHeader* out);

// Version 0x10 (memory clocks in cycles). Absent optional fields are 0, field "24" is 0xff.
struct NvVbiosTiming10 {
  uint8_t t_wr = 0, t_wtr = 0, cl = 0, t_rc = 0, t_rfc = 0, t_ras = 0, t_rp = 0, t_rcd_read = 0, t_rcd_write = 0, t_rrd = 0, unk13 = 0;
  uint8_t odt = 0;               // +0x0e bits 2:0 (also RON when the ramcfg version is 0x10 or later)
  uint8_t unk16 = 0, unk18 = 0, cwl = 0, unk20 = 0, unk21 = 0, unk24 = 0xff;
};
// Version 0x20: eleven u32 values, and the memory tweak specification's fields.
struct NvVbiosTiming20 {
  uint32_t value[11] = {};
  // Nouveau's fields: value 1 bits 4:0 CL, bits 11:7 CWL; value 2 bits 22:16 WR.
  uint8_t cl() const { return value[1] & 0x1f; }
  uint8_t cwl() const { return (value[1] >> 7) & 0x1f; }
  uint8_t wr() const { return (value[2] >> 16) & 0x7f; }
  // CONFIG0 - CONFIG5 (specification).
  uint8_t rc() const { return value[0] & 0xff; }
  uint16_t rfc() const { return (value[0] >> 8) & 0x1ff; }
  uint8_t ras() const { return (value[0] >> 17) & 0x7f; }
  uint8_t rp() const { return (value[0] >> 24) & 0x7f; }
  uint8_t config1_cl() const { return value[1] & 0x7f; }
  uint8_t wl() const { return (value[1] >> 7) & 0x7f; }
  uint8_t rd_rcd() const { return (value[1] >> 14) & 0x3f; }
  uint8_t wr_rcd() const { return (value[1] >> 20) & 0x3f; }
  uint8_t rpre() const { return value[2] & 0xf; }
  uint8_t wpre() const { return (value[2] >> 4) & 0xf; }
  uint8_t cdlr() const { return (value[2] >> 8) & 0x7f; }
  uint8_t w2r_bus() const { return (value[2] >> 24) & 0xf; }
  uint8_t r2w_bus() const { return (value[2] >> 28) & 0xf; }
  uint8_t pdex() const { return value[3] & 0x1f; }
  uint8_t pden2pdex() const { return (value[3] >> 5) & 0xf; }
  uint8_t faw() const { return (value[3] >> 9) & 0xff; }
  uint8_t aond() const { return (value[3] >> 17) & 0x7f; }
  uint8_t ccdl() const { return (value[3] >> 24) & 0xf; }
  uint8_t ccds() const { return (value[3] >> 28) & 0xf; }
  uint8_t refresh_lo() const { return value[4] & 0x7; }
  uint16_t refresh() const { return (value[4] >> 3) & 0xfff; }
  uint8_t rrd() const { return (value[4] >> 15) & 0x3f; }
  uint8_t delay0() const { return (value[4] >> 21) & 0x3f; }
  uint8_t adr_min() const { return value[5] & 0x7; }
  uint8_t wrcrc() const { return (value[5] >> 4) & 0x7f; }
  uint8_t offset0() const { return (value[5] >> 12) & 0x3f; }
  uint8_t delay0_msb() const { return (value[5] >> 18) & 0x3; }
  uint8_t offset1() const { return (value[5] >> 20) & 0xf; }
  uint8_t offset2() const { return (value[5] >> 24) & 0xf; }
  uint8_t config5_delay0() const { return (value[5] >> 28) & 0xf; }
  // +0x2c - +0x32 (nouveau's unnamed fields).
  uint16_t u2c = 0;
  uint8_t b2e = 0, b2f = 0, b30 = 0;
  uint16_t u31 = 0;
  bool has_tail = false;         // entry of 0x33 bytes or more
  // +0x2f - +0x37 as one little-endian 72-bit field (entry of 0x38 bytes or more), specification bit positions.
  bool has_strength = false;
  uint64_t strength_low = 0;     // bits 63:0 of +0x2f
  uint8_t strength_high = 0;     // bits 71:64
  uint8_t drive_strength() const { return strength_low & 0x3; }
  uint8_t voltage(uint32_t n) const;   // Voltage0 - Voltage5
  uint8_t r2p() const { return (strength_low >> 11) & 0x1f; }
  uint8_t rdcrc() const { return (strength_low >> 32) & 0xf; }
  bool has_timing22 = false;     // entry of 0x3c bytes or more
  uint32_t timing22 = 0;
  uint16_t rfcsba() const { return timing22 & 0x3ff; }
  uint8_t rfcsbr() const { return (timing22 >> 10) & 0xff; }
};
struct NvVbiosTimingEntry {
  uint8_t version = 0, index = 0;
  uint8_t length = 0;
  NvVbiosTiming10 v10;
  NvVbiosTiming20 v20;
};
// Entry `index` (the ramcfg's timing index). Absent past the count; Invalid for an entry too short for the version's required fields
// (0x10: 0x0f bytes; 0x20: 0x2c).
[[nodiscard]] NvVbiosTableStatus read_timing_entry(const NvVbiosRom& rom, const NvVbiosTimingHeader& header, uint8_t index, NvVbiosTimingEntry* out);

// GK104: values 0 - 7 to 0x10f290 - 0x10f2ac, 8 to 0x10f2cc, 9 to 0x10f2e8, 10 to 0x10f248, unchanged. False for a version 0x10 entry.
[[nodiscard]] bool gk104_write_timing(const NvVbiosTimingEntry& entry, driver::IRegisterSpace& bar0);

}  // namespace nv_vbios
}  // namespace hardware
