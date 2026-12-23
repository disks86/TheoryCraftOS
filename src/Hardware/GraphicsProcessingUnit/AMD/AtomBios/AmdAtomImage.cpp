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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

namespace hardware::amd_atom {

namespace {
namespace rom = legacy::ATOM_ROM_HEADER;
constexpr uint32_t kCommonHeaderBytes = legacy::ATOM_COMMON_TABLE_HEADER::kSize;   // 4
constexpr uint32_t kCommandHeaderBytes = 6;                                          // common header + attribute word (8.4)
constexpr char kAtiSignature[] = " 761295520";
constexpr uint8_t kIioStart = 1, kIioEnd = 9;
// Operand bytes after each IIO opcode 0-9, the opcode itself included (8.6): NOP 1, START 2, READ 3, WRITE 3, CLEAR 3, SET 3, MOVE_INDEX 4,
// MOVE_ATTR 4, MOVE_DATA 4, END 3.
constexpr uint8_t kIioLength[10] = {1, 2, 3, 3, 3, 3, 4, 4, 4, 3};

void copy_text(char* out, uint32_t capacity, StringView text) {
  uint32_t n = 0;
  for (char c : text) {
    if (n + 1 >= capacity) break;
    out[n++] = c;
  }
  out[n] = 0;
}
}  // namespace

AtomError AmdAtomImage::validate(ConstByteView image) {
  if (image.size() < kMinBytes) [[unlikely]] return AtomError::TooShort;
  if (image[0] != 0x55 || image[1] != 0xAA) [[unlikely]] return AtomError::NoRomSignature;
  // Rule 3: non-zero, and the four signature bytes at header + 4 inside the image. (A 0x49-byte image has only the low byte of the pointer.)
  uint8_t high = 0;
  if (!image.try_get(kRomHeaderPointer + 1, &high)) [[unlikely]] return AtomError::NoRomHeader;
  const uint32_t header = image[kRomHeaderPointer] | (uint32_t{high} << 8);
  if (header == 0 || uint64_t{header} + 8 > image.size()) [[unlikely]] return AtomError::NoRomHeader;
  const uint8_t* s = image.data() + header + 4;
  const bool atom = s[0] == 'A' && s[1] == 'T' && s[2] == 'O' && s[3] == 'M';
  const bool mota = s[0] == 'M' && s[1] == 'O' && s[2] == 'T' && s[3] == 'A';
  if (!atom && !mota) [[unlikely]] return AtomError::NoAtomSignature;
  return AtomError::None;
}

bool AmdAtomImage::u8(uint32_t offset, uint8_t* out) const { return image_.try_get(offset, out); }

bool AmdAtomImage::u16(uint32_t offset, uint16_t* out) const {
  if (!contains(offset, 2)) [[unlikely]] return false;
  *out = static_cast<uint16_t>(image_[offset] | (image_[offset + 1] << 8));
  return true;
}

bool AmdAtomImage::u32(uint32_t offset, uint32_t* out) const {
  if (!contains(offset, 4)) [[unlikely]] return false;
  *out = image_[offset] | (uint32_t{image_[offset + 1]} << 8) | (uint32_t{image_[offset + 2]} << 16) | (uint32_t{image_[offset + 3]} << 24);
  return true;
}

uint32_t AmdAtomImage::declared_length() const {
  uint8_t blocks = 0;
  return u8(2, &blocks) ? uint32_t{blocks} * 512 : 0;
}

bool AmdAtomImage::pci_code_type(uint8_t* code_type) const {
  uint16_t pcir = 0;
  if (!u16(kPciDataPointer, &pcir) || !contains(pcir, 0x18)) [[unlikely]] return false;
  if (image_[pcir] != 'P' || image_[pcir + 1] != 'C' || image_[pcir + 2] != 'I' || image_[pcir + 3] != 'R') [[unlikely]] return false;
  return u8(pcir + 0x14u, code_type);
}

bool AmdAtomImage::psp_directory_offset(uint32_t* offset) const {
  namespace v21 = legacy::ATOM_ROM_HEADER_V2_1;
  if (rom_frev_ < 2 || rom_size_ < v21::ulPSPDirTableOffset.end()) return false;
  return u32(rom_header_ + v21::ulPSPDirTableOffset.offset, offset);
}

AtomError AmdAtomImage::index_master(uint32_t master, uint32_t* entries) const {
  *entries = 0;
  if (master == 0) return AtomError::None;   // no tables of that kind: every lookup answers TableMissing
  uint16_t size = 0;
  if (!u16(master, &size) || size < kCommonHeaderBytes || !contains(master, size)) [[unlikely]] return AtomError::BadMasterTable;
  *entries = (size - kCommonHeaderBytes) / 2;
  return AtomError::None;
}

AtomTable AmdAtomImage::table(uint32_t master, uint32_t entries, uint32_t index, bool command) const {
  AtomTable t;
  uint16_t offset = 0;
  if (!open_ || index >= entries || !u16(master + kCommonHeaderBytes + 2 * index, &offset) || offset == 0) return t;   // TableMissing
  t.offset = offset;
  t.error = AtomError::TableMalformed;
  const uint32_t minimum = command ? kCommandHeaderBytes : kCommonHeaderBytes;
  if (!contains(offset, minimum)) [[unlikely]] return t;
  t.size = static_cast<uint16_t>(image_[offset] | (image_[offset + 1] << 8));
  t.frev = image_[offset + 2];
  t.crev = image_[offset + 3];
  if (t.size < minimum || !contains(offset, t.size)) [[unlikely]] return t;
  if (command) {
    t.ws_size = image_[offset + 4];
    t.ps_bytes = image_[offset + 5] & 0x7F;
    t.updated_by_utility = (image_[offset + 5] & 0x80) != 0;
  }
  t.error = AtomError::None;
  return t;
}

AtomTable AmdAtomImage::command_table(uint32_t index) const { return table(master_command_, command_entries_, index, true); }
AtomTable AmdAtomImage::data_table(uint32_t index) const { return table(master_data_, data_entries_, index, false); }

uint16_t AmdAtomImage::data_table_entry(uint32_t index) const {
  uint16_t offset = 0;
  if (!open_ || index >= data_entries_ || !u16(master_data_ + kCommonHeaderBytes + 2 * index, &offset)) return 0;
  return offset;
}

// 8.6: index the IIO programs of the IndirectIOAccess table. Bounded by the table's declared size, which table() checked against the image.
void AmdAtomImage::index_iio() {
  const AtomTable t = data_table(data::kIndirectIOAccess);
  if (!t.present()) return;
  iio_end_ = t.offset + t.size;
  uint32_t p = t.offset + kCommonHeaderBytes;
  while (p + 1 < iio_end_ && image_[p] == kIioStart) {
    const uint8_t id = image_[p + 1];
    const uint32_t body = p + 2;
    uint32_t q = body;
    for (;;) {
      if (q >= iio_end_) [[unlikely]] {   // the program runs off the table: nothing after it can be trusted
        iio_complete_ = false;
        return;
      }
      const uint8_t op = image_[q];
      if (op > kIioEnd) [[unlikely]] {    // unknown op: the stream cannot be resynchronised
        iio_complete_ = false;
        return;
      }
      if (op == kIioEnd) break;
      q += kIioLength[op];
    }
    if (iio_[id] == 0) ++iio_count_;
    iio_[id] = body;   // a later program with the same id replaces the earlier one, as both Linux copies do
    p = q + kIioLength[kIioEnd];
  }
}

bool AmdAtomImage::find(uint32_t start, uint32_t end, StringView pattern, uint32_t* at) const {
  if (end > image_.size()) end = static_cast<uint32_t>(image_.size());
  for (uint32_t i = start; i < end; ++i) {
    if (!contains(i, static_cast<uint32_t>(pattern.size()))) break;
    bool match = true;
    for (uint32_t k = 0; k < pattern.size() && match; ++k) match = image_[i + k] == static_cast<uint8_t>(pattern[k]);
    if (match) {
      *at = i;
      return true;
    }
  }
  return false;
}

// 7.7 name: skip `count` NUL-terminated strings at u16 0x6E, then CR LF; the name is the next text (up to 63 bytes), trailing spaces removed.
void AmdAtomImage::read_name() {
  copy_text(strings_.name, sizeof strings_.name, "--N/A--");
  uint8_t count = 0;
  uint16_t p16 = 0;
  if (!u8(kStringCountOffset, &count) || count == 0 || !u16(kStringPointer, &p16)) return;
  uint32_t p = p16;
  for (uint32_t s = 0; s < count; ++s) {
    while (p < image_.size() && image_[p] != 0) ++p;
    ++p;   // the NUL
  }
  p += 2;   // CR LF
  if (p >= image_.size()) return;
  uint32_t n = 0;
  while (n < sizeof strings_.name - 1 && p + n < image_.size() && image_[p + n] != 0) {
    strings_.name[n] = static_cast<char>(image_[p + n]);
    ++n;
  }
  while (n > 0 && strings_.name[n - 1] == ' ') --n;
  strings_.name[n] = 0;
}

// 7.7 part number: the first string, or the text at 0x80; when empty, the text after "ATOMBIOS" in bytes 3-1024 (one leading NUL skipped).
// Characters 0x20-0x7A are copied, at most 43.
void AmdAtomImage::read_part_number() {
  uint8_t count = 0;
  uint16_t p16 = 0;
  uint32_t p = 0x80;
  if (u8(kStringCountOffset, &count) && count != 0 && u16(kStringPointer, &p16)) p = p16;
  uint8_t first = 0;
  if (!u8(p, &first) || first == 0) {
    uint32_t at = 0;
    if (!find(3, 1024, "ATOMBIOS", &at)) return;
    p = at + 8;
    if (u8(p, &first) && first == 0) ++p;
  }
  uint32_t n = 0;
  while (n < sizeof strings_.part_number - 1 && p + n < image_.size()) {
    const uint8_t c = image_[p + n];
    if (c < 0x20 || c > 0x7A) break;
    strings_.part_number[n++] = static_cast<char>(c);
  }
  strings_.part_number[n] = 0;
}

// 7.7 version: "ATOMBIOSBK-AMD" searched from u16 0x6E up to u16 0x48 (bytes 3-1024 when that range is empty); 32 characters after the 18 of
// "ATOMBIOSBK-AMD VER".
void AmdAtomImage::read_version() {
  uint16_t from = 0, to = 0;
  if (!u16(kStringPointer, &from) || !u16(kRomHeaderPointer, &to)) return;
  uint32_t start = from, end = to;
  if (end <= start) {
    start = 3;
    end = 1024;
  }
  uint32_t at = 0;
  if (!find(start, end, "ATOMBIOSBK-AMD", &at)) return;
  const uint32_t p = at + 18;
  uint32_t n = 0;
  while (n < 32 && p + n < image_.size() && image_[p + n] != 0) {
    strings_.version[n] = static_cast<char>(image_[p + n]);
    ++n;
  }
  strings_.version[n] = 0;
}

// 7.7 date: "MM/DD/YY HH:MM" at 0x50, reported as "20YY/MM/DD HH:MM".
void AmdAtomImage::read_date() {
  if (!contains(kDateOffset, 14)) return;
  const uint8_t* d = image_.data() + kDateOffset;
  const char out[17] = {'2', '0', static_cast<char>(d[6]), static_cast<char>(d[7]), '/', static_cast<char>(d[0]), static_cast<char>(d[1]), '/',
                        static_cast<char>(d[3]), static_cast<char>(d[4]), ' ', static_cast<char>(d[9]), static_cast<char>(d[10]),
                        static_cast<char>(d[11]), static_cast<char>(d[12]), static_cast<char>(d[13]), 0};
  for (uint32_t i = 0; i < sizeof out; ++i) strings_.date[i] = out[i];
}

// 7.7 build: the config file name pointer (ROM header + 0x0C) points to two NUL-terminated strings before the ROM header; the build number is
// the text after them, up to the ROM header, at most 32 bytes.
void AmdAtomImage::read_build() {
  uint16_t p16 = 0;
  if (!u16(rom_header_ + rom::usConfigFilenameOffset.offset, &p16) || p16 == 0 || p16 >= rom_header_) return;
  uint32_t p = p16;
  for (uint32_t s = 0; s < 2; ++s) {
    while (p < rom_header_ && image_[p] != 0) ++p;
    if (p >= rom_header_) return;
    ++p;
  }
  uint32_t n = 0;
  while (n < 32 && p + n < rom_header_ && image_[p + n] != 0) {
    strings_.build[n] = static_cast<char>(image_[p + n]);
    ++n;
  }
  strings_.build[n] = 0;
}

void AmdAtomImage::read_strings() {
  read_name();
  read_part_number();
  read_version();
  read_date();
  read_build();
}

AtomError AmdAtomImage::open(ConstByteView image) {
  *this = AmdAtomImage();
  const AtomError valid = validate(image);
  if (valid != AtomError::None) [[unlikely]] return valid;
  image_ = image;
  for (uint32_t i = 0; i < 10; ++i) {
    if (image_[kAtiSignatureOffset + i] != static_cast<uint8_t>(kAtiSignature[i])) [[unlikely]] {
      image_ = ConstByteView();
      return AtomError::NoAtiSignature;
    }
  }
  rom_header_ = image_[kRomHeaderPointer] | (uint32_t{image_[kRomHeaderPointer + 1]} << 8);
  // The fields up to the master data table offset (0x22) must be inside the image.
  if (!contains(rom_header_, rom::usMasterDataTableOffset.end())) [[unlikely]] {
    *this = AmdAtomImage();
    return AtomError::NoRomHeader;
  }
  rom_size_ = static_cast<uint16_t>(image_[rom_header_] | (image_[rom_header_ + 1] << 8));
  rom_frev_ = image_[rom_header_ + 2];
  rom_crev_ = image_[rom_header_ + 3];
  uint16_t value = 0;
  (void)u16(rom_header_ + rom::usSubsystemVendorID.offset, &subsystem_vendor_);
  (void)u16(rom_header_ + rom::usSubsystemID.offset, &subsystem_id_);
  (void)u16(rom_header_ + rom::usMasterCommandTableOffset.offset, &value);
  master_command_ = value;
  (void)u16(rom_header_ + rom::usMasterDataTableOffset.offset, &value);
  master_data_ = value;
  AtomError error = index_master(master_command_, &command_entries_);
  if (error == AtomError::None) error = index_master(master_data_, &data_entries_);
  if (error != AtomError::None) [[unlikely]] {
    *this = AmdAtomImage();
    return error;
  }
  open_ = true;
  index_iio();
  const AtomTable firmware_info = data_table(data::kFirmwareInfo);
  if (firmware_info.present() && firmware_info.size >= legacy::ATOM_FIRMWARE_INFO::ulFirmwareRevision.end())
    (void)u32(firmware_info.offset + legacy::ATOM_FIRMWARE_INFO::ulFirmwareRevision.offset, &firmware_revision_);
  read_strings();
  return AtomError::None;
}

}  // namespace hardware::amd_atom
