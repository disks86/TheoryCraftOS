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

// The firmware of the GFX6 / GFX7 chips (docs/Hardware/AMD/SouthernSeaIslands.md section 8.1 and 8.2):
//   - the file names per chip and image, with the variants (MC si58, the GFX6 and GFX7 `_k_` SMC files, Kaveri's mec2, amdgpu's sdma1);
//   - three sets of files: amdgpu's (`amdgpu/`, new format), radeon's new-format files and radeon's legacy upper-case files (`radeon/`). All
//     images of a device come from one set (8.1: "a mix of legacy and new files is an error"); the set also tells the CP which indirect-buffer
//     opcode the images accept (10.1);
//   - the container of 8.2 (through the FirmwarePspSmu unit's parsers for the common header, gfx, RLC and SMC; MC and SDMA type fields here),
//     legacy files (big-endian words, sizes of the legacy table), jump tables.
//
// Every file is untrusted: parsed with ByteReader / firmware_slice, every offset and size checked; a parse that fails leaves the image empty.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::amd_si {

enum class FirmwareKind : uint8_t { Pfp, Me, Ce, Mec, Mec2, Rlc, Mc, Sdma, Sdma1, Smc, Count };
inline constexpr uint32_t kFirmwareKindCount = static_cast<uint32_t>(FirmwareKind::Count);
const char* firmware_kind_name(FirmwareKind kind);

enum class FirmwareSet : uint8_t { Amdgpu, Radeon, RadeonLegacy, Count };
inline constexpr uint32_t kFirmwareSetCount = static_cast<uint32_t>(FirmwareSet::Count);
const char* firmware_set_name(FirmwareSet set);
inline constexpr bool legacy_format(FirmwareSet set) { return set == FirmwareSet::RadeonLegacy; }

enum class FirmwareError : uint8_t {
  None,
  NotFound,        // no file of any name
  Truncated,       // the file ends inside its header or a table
  SizeMismatch,    // size_bytes is not the file's size (8.2)
  BadVersion,      // a header version the type does not have
  BadOffset,       // an offset/size pair outside the file, or a jump table outside the payload
  BadLegacySize,   // a legacy file whose size is not the legacy table's (8.1)
  NotApplicable,   // the chip has no such image (MEC on GFX6, MC and SMC on APUs, ...)
  OutOfMemory,
};
const char* firmware_error_name(FirmwareError error);

// What selects a variant (8.1): the PCI device and revision, and MC_SEQ_MISC0 for the si58 memory controller file.
struct FirmwareSelection {
  Chip chip = Chip::Count;
  uint16_t device = 0;
  uint8_t revision = 0;
  uint32_t mc_seq_misc0 = 0;
};

// Whether the chip has the image at all (8.1 table).
bool firmware_applies(Chip chip, FirmwareKind kind);

using FirmwareName = FixedString<48>;
inline constexpr uint32_t kMaxFirmwareNames = 3;
struct FirmwareNames {
  FirmwareName names[kMaxFirmwareNames];
  uint32_t count = 0;
};
// The names to try for `kind` in `set`, preferred first (8.1). Empty when the image does not apply to the chip or does not exist in the set.
FirmwareNames firmware_names(const FirmwareSelection& selection, FirmwareSet set, FirmwareKind kind);

// 8.1: the variant rules on their own (also used by the names above).
bool uses_si58_mc(Chip chip, uint32_t mc_seq_misc0);
// The SMC file stem ("pitcairn_k", "banks_k_2", "hainan"), radeon's GFX7 `_k_` rule included when `radeon_rules` is true.
const char* smc_stem(const FirmwareSelection& selection, bool radeon_rules);

// The legacy sizes of 8.1. Words except SMC (bytes). 0 for an image the chip does not have.
uint32_t legacy_words(Chip chip, FirmwareKind kind);
uint32_t legacy_mc2_words(Chip chip);
uint32_t legacy_smc_bytes(Chip chip);
// SMC load address of a legacy file (8.1): 0x10000 on GFX6, 0x20000 on GFX7.
uint32_t legacy_smc_start(Generation generation);

// One parsed image. The file stays in `file_`; the views point into it.
class AmdSiFirmwareImage {
 public:
  explicit AmdSiFirmwareImage(allocators::IAllocator& allocator) : file_(allocator) {}
  AmdSiFirmwareImage(const AmdSiFirmwareImage&) = delete;
  AmdSiFirmwareImage& operator=(const AmdSiFirmwareImage&) = delete;

  // Takes the file (replacing `file`'s contents is the caller's business; this copies it) and parses it as `kind` of `set` for `chip`.
  [[nodiscard]] FirmwareError parse(Chip chip, FirmwareKind kind, FirmwareSet set, ConstByteView file);
  void clear();

  bool present() const { return present_; }
  FirmwareKind kind() const { return kind_; }
  FirmwareSet set() const { return set_; }
  bool legacy() const { return legacy_format(set_); }
  // The microcode as 32-bit words in the order they are written to the engine (legacy files byte-swapped, new files little-endian).
  uint32_t word_count() const { return static_cast<uint32_t>(payload_.size() / 4); }
  uint32_t word(uint32_t index) const;
  // The payload as bytes (the SMC is uploaded as a byte stream, 8.4).
  ConstByteView payload() const { return payload_; }
  // 8.2 ucode_version (0 for legacy files): written to the engine's address register after the load on GFX7 (7.7, 7.8).
  uint32_t ucode_version() const { return ucode_version_; }
  uint32_t feature_version() const { return feature_version_; }
  // The jump table in words inside the payload (GFX7 CP images, SDMA; 15.3): legacy 96 words at 2048 (PFP, ME, CE) or 4096 (MEC).
  uint32_t jump_table_offset() const { return jt_offset_; }
  uint32_t jump_table_words() const { return jt_words_; }
  // SMC: where the image is loaded (the header's ucode_start_addr, or the legacy address).
  uint32_t smc_start() const { return smc_start_; }
  // MC v1.0: the (index, data) I/O table of the file, as pairs of little-endian words; empty for legacy files (the driver's table is used).
  uint32_t mc_io_pairs() const { return static_cast<uint32_t>(mc_io_.size() / 8); }
  void mc_io_pair(uint32_t index, uint32_t* register_index, uint32_t* data) const;
  // RLC v1.0 fields kept for the RLC set-up of 15.3.
  uint32_t rlc_save_and_restore_offset() const { return rlc_save_restore_; }
  uint32_t rlc_clear_state_descriptor_offset() const { return rlc_clear_state_; }

 private:
  [[nodiscard]] FirmwareError parse_new(Chip chip, FirmwareKind kind);
  [[nodiscard]] FirmwareError parse_legacy(Chip chip, FirmwareKind kind);

  ByteBuffer file_;
  bool present_ = false;
  FirmwareKind kind_ = FirmwareKind::Count;
  FirmwareSet set_ = FirmwareSet::Count;
  ConstByteView payload_;
  ConstByteView mc_io_;
  uint32_t ucode_version_ = 0, feature_version_ = 0;
  uint32_t jt_offset_ = 0, jt_words_ = 0;
  uint32_t smc_start_ = 0;
  uint32_t rlc_save_restore_ = 0, rlc_clear_state_ = 0;
};

// Every image a device needs, loaded from one set (8.1).
class AmdSiFirmware {
 public:
  explicit AmdSiFirmware(allocators::IAllocator& allocator);
  AmdSiFirmware(const AmdSiFirmware&) = delete;
  AmdSiFirmware& operator=(const AmdSiFirmware&) = delete;

  struct Result {
    FirmwareError error = FirmwareError::None;
    FirmwareKind failed = FirmwareKind::Count;   // the image that failed
    FirmwareName name;                           // the first name tried for it (for status texts)
    bool smc_missing = false;                    // 8.1: not fatal, power management stays off
    bool mc_missing = false;                     // 8.1: fatal on a discrete card unless the MC already runs (the caller decides)
  };
  // Picks the set by the first CP image found (amdgpu, then radeon new, then radeon legacy) and loads every image of the chip from that set.
  // `mc_running` makes a missing MC image ordinary. Kaveri's mec2 falls back to the MEC image and amdgpu's sdma1 to sdma when absent
  // (7.8 step 5, 7.10 step 3). On failure nothing stays loaded.
  [[nodiscard]] Result load(driver::IFirmwareSource& source, const FirmwareSelection& selection, bool mc_running);

  bool loaded() const { return loaded_; }
  FirmwareSet set() const { return set_; }
  // The image for `kind`; for Mec2 and Sdma1 the fallback image when the file was absent. Empty image when the chip has none.
  const AmdSiFirmwareImage& image(FirmwareKind kind) const;
  // 10.1: the indirect-buffer opcode the loaded CP images take on GFX6 (0x32 with radeon images, 0x3F with amdgpu images); 0x3F on GFX7.
  uint8_t indirect_buffer_opcode(Generation generation) const;
  void clear();

 private:
  [[nodiscard]] FirmwareError load_one(driver::IFirmwareSource& source, const FirmwareSelection& selection, FirmwareKind kind, FirmwareSet set,
                                       AmdSiFirmwareImage& image, FirmwareName* first_name);

  ByteBuffer scratch_;
  AmdSiFirmwareImage images_[kFirmwareKindCount];
  bool loaded_ = false;
  FirmwareSet set_ = FirmwareSet::Count;
};

}  // namespace hardware::amd_si
