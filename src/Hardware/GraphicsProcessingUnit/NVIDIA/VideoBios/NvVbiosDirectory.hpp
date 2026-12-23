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

// The two directory structures of the NVIDIA video BIOS (docs/Hardware/Nvidia/VideoBios.md sections 1 and 6): the BIT ("BIOS
// information table", NV4x and later) with its tokens, and the BMP (NV04 - NV3x) with its version-dependent fields; and the VBIOS version
// number taken from whichever the image has.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

// --- BIT ---------------------------------------------------------------------------------------------------------------------------------

struct NvVbiosBitToken {
  uint8_t id = 0;
  uint8_t version = 0;
  uint16_t length = 0;          // bytes of data
  uint32_t offset = 0;          // ROM address of the data (u16 in 6-byte tokens, u32 in 8-byte ones)
  uint32_t at = 0;              // raw offset of the token itself
  // A token whose data offset is 0, or whose id is 'N', carries nothing (BIT specification).
  bool nop() const { return offset == 0 || id == 'N'; }
};

enum class NvVbiosBitStatus : uint8_t {
  Ok,
  NotFound,       // no BIT signature in the image
  Truncated,      // the header or the token array runs past the image
  BadHeader,      // "BIT\0" missing, header shorter than 12 bytes, or a token size other than 6 or 8
  BadChecksum,    // every BIT header found fails the 8-bit checksum
};
const char* bit_status_name(NvVbiosBitStatus status);

class NvVbiosBit {
 public:
  static constexpr uint16_t kBcdVersion = 0x0100;
  static constexpr uint8_t kMinHeaderSize = 12;

  // Finds the first BIT signature (FF B8 'B' 'I' 'T') whose header is valid and whose checksum is right; a header that fails is
  // passed over and the search goes on. The status of the first one found is returned when none is good.
  [[nodiscard]] NvVbiosBitStatus open(const NvVbiosRom& rom);

  uint32_t offset() const { return offset_; }
  uint16_t version() const { return version_; }
  uint8_t header_size() const { return header_size_; }
  uint8_t token_size() const { return token_size_; }
  uint8_t token_count() const { return token_count_; }

  // Token `index` of the array (NOP tokens included).
  [[nodiscard]] bool token(uint32_t index, NvVbiosBitToken* out) const;
  // The first token with `id` that is not a NOP token.
  [[nodiscard]] bool find(uint8_t id, NvVbiosBitToken* out) const;
  // ... and with `version`.
  [[nodiscard]] bool find(uint8_t id, uint8_t version, NvVbiosBitToken* out) const;

  // Checked reads of a token's data at `field` (from the data's start): false when the field does not lie within the token's length
  // ("older tokens are shorter") or outside the image.
  [[nodiscard]] bool read8(const NvVbiosBitToken& token, uint32_t field, uint8_t* out) const;
  [[nodiscard]] bool read16(const NvVbiosBitToken& token, uint32_t field, uint16_t* out) const;
  [[nodiscard]] bool read32(const NvVbiosBitToken& token, uint32_t field, uint32_t* out) const;

 private:
  [[nodiscard]] NvVbiosBitStatus parse_at(uint32_t at);

  const NvVbiosRom* rom_ = nullptr;
  uint32_t offset_ = 0;
  uint16_t version_ = 0;
  uint8_t header_size_ = 0, token_size_ = 0, token_count_ = 0;
};

// --- BMP ---------------------------------------------------------------------------------------------------------------------------------

enum class NvVbiosBmpStatus : uint8_t {
  Ok,
  NotFound,       // no BMP signature
  Truncated,      // fewer than 8 bytes (the checksummed part) after the signature
  BadChecksum,    // the 8 bytes at the signature do not add up to 0
  BadVersion,     // major above 5, or below 5 with a minor other than 1
  NoData,         // major version 0: carries nothing useful
};
const char* bmp_status_name(NvVbiosBmpStatus status);

// A field of the BMP that a version may lack.
template <class T>
struct NvVbiosBmpField {
  bool present = false;
  T value = 0;
};

// What the BMP says, field by field (section 6, "BMP structure"). A field beyond the version's usable length is absent.
struct NvVbiosBmpInfo {
  uint8_t major = 0, minor = 0;
  uint32_t length = 0;                         // usable length for the version
  uint8_t feature = 0;                         // +9: bit 4 mobile or Quadro, bit 5 flat-panel tables, bit 6 TV BIOS
  uint8_t bcd_version[4] = {};                 // +10 .. +13: micro, minor, chip, major
  NvVbiosBmpField<uint16_t> init_script[2];    // +14/+16 (major < 2), +18/+20 (major 2 up to 5.10)
  NvVbiosBmpField<uint16_t> memory_init_table, sdr_sequence_table, ddr_sequence_table;   // +24/+26/+28 (major 3 and later)
  NvVbiosBmpField<uint8_t> i2c_crt, i2c_tv, i2c_panel;          // +54/+55/+56, or absolute 0x48 - 0x4a on majors 2 and 3
  NvVbiosBmpField<uint8_t> i2c_pair_write[2], i2c_pair_read[2]; // +58/+59, +60/+61 (absolute 0x4c - 0x4f on BMP < 4)
  uint32_t max_vco_khz = 256000, min_vco_khz = 128000;          // +67 / +71, defaults
  bool vco_from_table = false;
  NvVbiosBmpField<uint32_t> init_table;        // +75: raw offset of the 14-byte init table (5.10 and later)
  NvVbiosBmpField<uint16_t> tmds_script_table[2];   // +89 / +91
  NvVbiosBmpField<uint16_t> lvds_single_link_a;     // +95
  NvVbiosBmpField<uint16_t> fp_mode_table, fp_strap_table;            // +105 / +107
  NvVbiosBmpField<uint16_t> lvds_manufacturer_table, lvds_strap_table; // +117 / +119
  NvVbiosBmpField<uint16_t> pll_limits_table;  // +142 (5.24 and later)
  NvVbiosBmpField<uint16_t> perf_table;        // +0x94 (minor 0x25 and later)
  uint32_t dual_link_khz = 90000;              // +156 (10 kHz units), default 90 MHz
  bool dual_link_from_table = false;
  uint8_t min_front_porch = 0x4b;              // default minimum digital front porch (the FP mode table 0x20 header may replace it)
  bool old_style_init = false;                 // major < 5 or minor < 0x10
  bool dcb_pointer_valid = false;              // ROM 0x36 is a DCB pointer only from major 5
};

class NvVbiosBmp {
 public:
  [[nodiscard]] NvVbiosBmpStatus open(const NvVbiosRom& rom);
  uint32_t offset() const { return offset_; }
  const NvVbiosBmpInfo& info() const { return info_; }
  // The usable length of a BMP of this version (0 for an invalid version).
  static uint32_t usable_length(uint8_t major, uint8_t minor);

 private:
  uint32_t offset_ = 0;
  NvVbiosBmpInfo info_;
};

// --- Version -----------------------------------------------------------------------------------------------------------------------------

struct NvVbiosVersion {
  uint8_t major = 0, chip = 0, minor = 0, micro = 0, patch = 0;
  bool has_patch = false;
  enum class Source : uint8_t { None, Bit, Bmp } source = Source::None;
};

// From BIT 'i' when its length is at least 4 (bytes +3, +2, +1, +0, and +4 when the length is at least 5), else from the BMP (bytes +13,
// +12, +11, +10, no patch). `bit` or `bmp` may be nullptr. False when neither gives one.
[[nodiscard]] bool read_version(const NvVbiosRom& rom, const NvVbiosBit* bit, const NvVbiosBmp* bmp, NvVbiosVersion* out);

}  // namespace nv_vbios
}  // namespace hardware
