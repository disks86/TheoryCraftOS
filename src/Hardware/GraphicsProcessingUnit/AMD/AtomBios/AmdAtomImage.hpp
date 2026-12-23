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

// An ATOM video BIOS image, validated and indexed (docs/Hardware/AMD/AtomBios.md sections 1.2, 3.1, 7.2, 7.3, 7.7, 8.1-8.4 and 8.6).
//
// The image is untrusted bytes: every offset the image gives (ROM header, master tables, table headers, declared table sizes, the IIO
// programs, the identification strings) is checked against the image before it is used, which the Linux parsers do not do (AtomBios.md
// section 16, "Image trust"). A table whose header or declared size leaves the image is reported as malformed, never read.
//
// The object keeps a view of the image, not a copy: the bytes must outlive it. It allocates nothing, is immutable after open(), and may
// be read from any number of threads at once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_atom {

// Where a table of a master list is, and what its header says (AtomBios.md 8.3, 8.4).
struct AtomTable {
  AtomError error = AtomError::TableMissing;   // None: present and inside the image
  uint32_t offset = 0;                         // absolute image offset of the 4-byte common header
  uint16_t size = 0;                           // declared structure size, header included
  uint8_t frev = 0, crev = 0;                  // format and content revision
  // Command tables only (8.4): the attribute word at +4.
  uint8_t ws_size = 0;                         // byte at +4: workspace size as the header declares it
  uint8_t ps_bytes = 0;                        // byte at +5 & 0x7F: parameter space size in bytes
  bool updated_by_utility = false;             // bit 15 of the u16 at +4
  bool present() const { return error == AtomError::None; }
};

// The identification strings of section 7.7, each NUL-terminated in a fixed buffer (no allocation).
struct AtomStrings {
  char name[64] = {};          // "--N/A--" when absent
  char part_number[44] = {};   // at most 43 characters (BIOS_STRING_LENGTH)
  char version[33] = {};       // 32 characters after "ATOMBIOSBK-AMD VER"
  char date[17] = {};          // "20YY/MM/DD HH:MM", empty when the image has no date field
  char build[33] = {};         // empty when absent
};

class AmdAtomImage {
 public:
  static constexpr uint32_t kMinBytes = 0x49;
  static constexpr uint32_t kRomHeaderPointer = 0x48;
  static constexpr uint32_t kAtiSignatureOffset = 0x30;
  static constexpr uint32_t kPciDataPointer = 0x18;
  static constexpr uint32_t kStringCountOffset = 0x2F;
  static constexpr uint32_t kStringPointer = 0x6E;
  static constexpr uint32_t kDateOffset = 0x50;
  static constexpr uint32_t kIioProgramCount = 256;

  // Section 7.2 rules 1-4: what every image source checks before it accepts a candidate.
  [[nodiscard]] static AtomError validate(ConstByteView image);

  // Validates (7.2), checks the ATI signature (7.3), and indexes the ROM header, both master tables, the firmware revision, the IIO
  // programs and the identification strings. The view is kept: the image must outlive this object.
  [[nodiscard]] AtomError open(ConstByteView image);
  bool is_open() const { return open_; }
  ConstByteView bytes() const { return image_; }

  // Bounds-checked little-endian reads of the image; false (and *out unchanged) outside it.
  [[nodiscard]] bool u8(uint32_t offset, uint8_t* out) const;
  [[nodiscard]] bool u16(uint32_t offset, uint16_t* out) const;
  [[nodiscard]] bool u32(uint32_t offset, uint32_t* out) const;
  // [offset, offset + bytes) lies inside the image (no wrap-around).
  bool contains(uint32_t offset, uint32_t bytes) const { return uint64_t{offset} + bytes <= image_.size(); }

  // Section 1.2: the x86 image length (byte 2 x 512) and the PCI data structure's code type (radeon accepts only 0, x86). False when the
  // image has no PCI data structure ("PCIR") inside it.
  uint32_t declared_length() const;
  [[nodiscard]] bool pci_code_type(uint8_t* code_type) const;

  // The ROM header (8.1).
  uint32_t rom_header() const { return rom_header_; }
  uint8_t rom_header_frev() const { return rom_frev_; }
  uint8_t rom_header_crev() const { return rom_crev_; }
  // ROM header 2.x (atom_rom_header_v2_1/2_2): the format atomfirmware images carry. Which table layouts a chip uses is decided by the chip
  // (amdgpu: VEGA10 and later are atomfirmware, section 1.1); this only says what the header claims.
  bool atomfirmware_header() const { return rom_frev_ >= 2; }
  // atom_rom_header_v2_1/2_2 pspdirtableoffset (+0x24); false when the header is 1.x or too short.
  [[nodiscard]] bool psp_directory_offset(uint32_t* offset) const;
  uint16_t subsystem_vendor() const { return subsystem_vendor_; }
  uint16_t subsystem_id() const { return subsystem_id_; }
  uint32_t master_command_table() const { return master_command_; }
  uint32_t master_data_table() const { return master_data_; }

  // Entry `index` of the master command / data table (8.2), with its header checked (8.3, 8.4).
  AtomTable command_table(uint32_t index) const;
  AtomTable data_table(uint32_t index) const;
  // The raw u16 of a master data entry (0 when absent): SET_DATA_BLOCK's value, which the interpreter uses even for a table it cannot check.
  uint16_t data_table_entry(uint32_t index) const;

  // 7.3 step 3: FirmwareInfo's ulFirmwareRevision / firmware_revision (u32 at +4); 0 when there is no firmware info.
  uint32_t firmware_revision() const { return firmware_revision_; }

  // 8.6: the start of the body of IIO program `id` (after its START op), 0 when there is none. Read programs have id = port, write programs
  // 0x80 | port. Programs run only inside [iio_start(), iio_end()).
  uint32_t iio_program(uint8_t id) const { return iio_[id]; }
  uint32_t iio_end() const { return iio_end_; }
  uint32_t iio_program_count() const { return iio_count_; }
  bool iio_index_complete() const { return iio_complete_; }   // false: an unknown op or the table end stopped the indexing early

  const AtomStrings& strings() const { return strings_; }

 private:
  [[nodiscard]] AtomError index_master(uint32_t master, uint32_t* entries) const;
  AtomTable table(uint32_t master, uint32_t entries, uint32_t index, bool command) const;
  void index_iio();
  void read_strings();
  void read_name();
  void read_part_number();
  void read_version();
  void read_date();
  void read_build();
  // The offset of `pattern` in [start, end), the whole pattern inside the image; false when absent.
  bool find(uint32_t start, uint32_t end, StringView pattern, uint32_t* at) const;

  ConstByteView image_;
  bool open_ = false;
  uint32_t rom_header_ = 0;
  uint8_t rom_frev_ = 0, rom_crev_ = 0;
  uint16_t rom_size_ = 0;
  uint16_t subsystem_vendor_ = 0, subsystem_id_ = 0;
  uint32_t master_command_ = 0, master_data_ = 0;
  uint32_t command_entries_ = 0, data_entries_ = 0;
  uint32_t firmware_revision_ = 0;
  uint32_t iio_[kIioProgramCount] = {};
  uint32_t iio_end_ = 0, iio_count_ = 0;
  bool iio_complete_ = true;
  AtomStrings strings_;
};

}  // namespace hardware::amd_atom
