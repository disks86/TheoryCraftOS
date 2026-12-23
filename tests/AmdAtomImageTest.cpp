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

// Host test of AmdAtomImage (docs/Hardware/AMD/AtomBios.md 1.2, 7.2, 7.3, 7.7, 8.1-8.4, 8.6): validation rule by rule, master and table
// lookups (present, missing, malformed), the identification strings, the IIO index, and every truncated prefix and single-bit flip of a
// complete image.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

// An image with strings, a firmware info table, an IIO table and two command tables.
std::vector<uint8_t> full_image() {
  ImageBuilder b;
  std::vector<uint8_t>& raw = b.bytes();
  put_text(raw, 0x50, "12/31/19 23:59", false);
  raw[0x2F] = 2;                       // two identification strings
  put16(raw, 0x6E, 0xA0);
  put_text(raw, 0xA0, "113-PARTNUM-01");
  put_text(raw, 0xAF, "ASIC");
  put_text(raw, 0xB4, "\r\nAMD Radeon Test Board   ");
  put_text(raw, 0xCF, "ATOMBIOSBK-AMD VER017.001.000.042.012345");
  put16(raw, ImageBuilder::kRomHeader + 0x0C, 0xF8);   // config file name, change list, build
  put_text(raw, 0xF8, "c");
  put_text(raw, 0xFA, "L");
  put_text(raw, 0xFC, "B42");
  // FirmwareInfo (data 4): revision, default sclk/mclk.
  std::vector<uint8_t> fw(0x60, 0);
  put32(fw, 0, 0x01020304);
  put32(fw, 4, 30000);
  put32(fw, 8, 80000);
  b.data(data::kFirmwareInfo, fw, 2, 2);
  // IndirectIOAccess (data 23): read program 1, write program 0x81, then an END of the list.
  b.data(data::kIndirectIOAccess, {1, 0x01, 2, 0x10, 0x00, 9, 0, 0,          // START 1: READ 0x0010, END
                                   1, 0x81, 8, 32, 0, 0, 3, 0x11, 0x00, 9, 0, 0});  // START 0x81: MOVE_DATA 32/0/0, WRITE 0x0011, END
  b.command(command::kASIC_Init, {kEot}, 4, 8);
  b.command(command::kSetPixelClock, {kNop, kEot}, 0, 0, 1, 7);
  return b.build();
}

void test_validate() {
  std::vector<uint8_t> image = full_image();
  CHECK(AmdAtomImage::validate(view(image)) == AtomError::None);
  CHECK(AmdAtomImage::validate(ConstByteView(image.data(), 0x48)) == AtomError::TooShort);
  std::vector<uint8_t> bad = image;
  bad[1] = 0xAB;
  CHECK(AmdAtomImage::validate(view(bad)) == AtomError::NoRomSignature);
  bad = image;
  put16(bad, 0x48, 0);
  CHECK(AmdAtomImage::validate(view(bad)) == AtomError::NoRomHeader);
  bad = image;
  put16(bad, 0x48, static_cast<uint32_t>(bad.size() - 7));   // header + 8 one byte past the end
  CHECK(AmdAtomImage::validate(view(bad)) == AtomError::NoRomHeader);
  bad = image;
  put_text(bad, ImageBuilder::kRomHeader + 4, "MOTA", false);
  CHECK(AmdAtomImage::validate(view(bad)) == AtomError::None);       // byte-reversed signature accepted (7.2 rule 4)
  put_text(bad, ImageBuilder::kRomHeader + 4, "ATOX", false);
  CHECK(AmdAtomImage::validate(view(bad)) == AtomError::NoAtomSignature);
  bad = image;
  bad[0x31] = 'X';
  CHECK(AmdAtomImage::validate(view(bad)) == AtomError::None);       // the ATI signature is the parser's check, not the validity check
  AmdAtomImage parsed;
  CHECK(parsed.open(view(bad)) == AtomError::NoAtiSignature);
  CHECK(!parsed.is_open());
}

void test_open_and_tables() {
  std::vector<uint8_t> image = full_image();
  AmdAtomImage a;
  CHECK(a.open(view(image)) == AtomError::None);
  CHECK(a.is_open());
  CHECK(a.rom_header() == ImageBuilder::kRomHeader);
  CHECK(a.rom_header_frev() == 1 && a.rom_header_crev() == 1);
  CHECK(!a.atomfirmware_header());
  uint32_t psp = 0;
  CHECK(!a.psp_directory_offset(&psp));
  CHECK(a.master_command_table() == ImageBuilder::kMasterCommand);
  CHECK(a.master_data_table() == ImageBuilder::kMasterData);
  CHECK(a.firmware_revision() == 0x01020304);
  CHECK(a.declared_length() == ((image.size() + 511) / 512) * 512);

  AtomTable t = a.command_table(command::kASIC_Init);
  CHECK(t.present());
  CHECK(t.ws_size == 4 && t.ps_bytes == 8 && !t.updated_by_utility);
  CHECK(t.size == 7 && t.frev == 1 && t.crev == 1);
  t = a.command_table(command::kSetPixelClock);
  CHECK(t.present() && t.crev == 7);
  CHECK(a.command_table(command::kSetEngineClock).error == AtomError::TableMissing);
  CHECK(a.command_table(81).error == AtomError::TableMissing);    // beyond the master table's declared entries
  CHECK(a.command_table(1000).error == AtomError::TableMissing);
  t = a.data_table(data::kFirmwareInfo);
  CHECK(t.present() && t.frev == 2 && t.crev == 2 && t.size == 0x64);
  CHECK(a.data_table_entry(data::kFirmwareInfo) == t.offset);
  CHECK(a.data_table_entry(data::kLCD_Info) == 0);
  CHECK(a.data_table(data::kLCD_Info).error == AtomError::TableMissing);

  // A table whose declared size runs past the image is malformed; so is a command table shorter than its 6-byte header.
  std::vector<uint8_t> bad = image;
  put16(bad, t.offset, 0xFFF0);
  AmdAtomImage b;
  CHECK(b.open(view(bad)) == AtomError::None);
  CHECK(b.data_table(data::kFirmwareInfo).error == AtomError::TableMalformed);
  CHECK(b.firmware_revision() == 0);
  bad = image;
  const uint32_t init = a.command_table(command::kASIC_Init).offset;
  put16(bad, init, 5);
  CHECK(b.open(view(bad)) == AtomError::None);
  CHECK(b.command_table(command::kASIC_Init).error == AtomError::TableMalformed);
  bad = image;
  put16(bad, ImageBuilder::kMasterCommand + 4 + 2 * command::kEnableCRTC, static_cast<uint32_t>(bad.size() - 2));
  CHECK(b.open(view(bad)) == AtomError::None);
  CHECK(b.command_table(command::kEnableCRTC).error == AtomError::TableMalformed);

  // Master tables leaving the image fail open().
  bad = image;
  put16(bad, ImageBuilder::kRomHeader + 0x1E, static_cast<uint32_t>(bad.size() - 1));
  CHECK(b.open(view(bad)) == AtomError::BadMasterTable);
  CHECK(!b.is_open());
  bad = image;
  put16(bad, ImageBuilder::kMasterData, 0x7000);
  CHECK(b.open(view(bad)) == AtomError::BadMasterTable);
  bad = image;
  put16(bad, ImageBuilder::kMasterData, 3);
  CHECK(b.open(view(bad)) == AtomError::BadMasterTable);
  // A ROM header cut short (master data offset outside the image).
  bad = image;
  put16(bad, 0x48, static_cast<uint32_t>(bad.size() - 0x10));
  put_text(bad, bad.size() - 0x10 + 4, "ATOM", false);
  CHECK(b.open(view(bad)) == AtomError::NoRomHeader);
  // No master data table at all: every data lookup misses, no firmware revision, no IIO programs.
  bad = image;
  put16(bad, ImageBuilder::kRomHeader + 0x20, 0);
  CHECK(b.open(view(bad)) == AtomError::None);
  CHECK(b.data_table(data::kFirmwareInfo).error == AtomError::TableMissing);
  CHECK(b.iio_program_count() == 0);

  // ROM header 2.1 with the PSP directory offset.
  bad = image;
  bad[ImageBuilder::kRomHeader + 2] = 2;
  put16(bad, ImageBuilder::kRomHeader, 0x28);
  put32(bad, ImageBuilder::kRomHeader + 0x24, 0x00123456);
  CHECK(b.open(view(bad)) == AtomError::None);
  CHECK(b.atomfirmware_header());
  CHECK(b.psp_directory_offset(&psp) && psp == 0x00123456);
}

void test_pci_code_type() {
  std::vector<uint8_t> image = full_image();
  AmdAtomImage a;
  CHECK(a.open(view(image)) == AtomError::None);
  uint8_t type = 0xFF;
  CHECK(!a.pci_code_type(&type));   // no PCIR yet
  put16(image, 0x18, 0x180);
  put_text(image, 0x180, "PCIR", false);
  image[0x180 + 0x14] = 3;
  CHECK(a.open(view(image)) == AtomError::None);
  CHECK(a.pci_code_type(&type) && type == 3);
}

void test_strings() {
  std::vector<uint8_t> image = full_image();
  AmdAtomImage a;
  CHECK(a.open(view(image)) == AtomError::None);
  const AtomStrings& s = a.strings();
  CHECK(strcmp(s.name, "AMD Radeon Test Board") == 0);
  CHECK(strcmp(s.part_number, "113-PARTNUM-01") == 0);
  CHECK(strcmp(s.version, "017.001.000.042.012345") == 0);
  CHECK(strcmp(s.date, "2019/12/31 23:59") == 0);
  CHECK(strcmp(s.build, "B42") == 0);

  // No identification strings: name "--N/A--", part number from 0x80, and when that is empty the text after "ATOMBIOS" (one NUL skipped).
  std::vector<uint8_t> b = image;
  b[0x2F] = 0;
  put_text(b, 0x80, "PN80");
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(strcmp(a.strings().name, "--N/A--") == 0);
  CHECK(strcmp(a.strings().part_number, "PN80") == 0);
  b[0x80] = 0;
  for (uint32_t i = 0xCF; i < 0xF8; ++i) b[i] = 0;   // no version string either
  put_text(b, 0x90, "ATOMBIOS");
  put_text(b, 0x99, "SEARCHED{}~");                  // characters above 0x7A end the copy
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(strcmp(a.strings().part_number, "SEARCHED") == 0);
  CHECK(a.strings().version[0] == 0);
  // A part number of more than 43 characters is cut at 43.
  b = image;
  put_text(b, 0xA0, std::string(50, 'Q'));
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(strlen(a.strings().part_number) == 43);
  // A config file name pointer at or after the ROM header: no build.
  b = image;
  put16(b, ImageBuilder::kRomHeader + 0x0C, ImageBuilder::kRomHeader + 8);
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(a.strings().build[0] == 0);
  // Version search range empty (u16 0x6E >= u16 0x48): bytes 3-1024 are searched instead.
  b = image;
  put16(b, 0x6E, 0x200);
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(strcmp(a.strings().version, "017.001.000.042.012345") == 0);
  // Name strings that leave the image: N/A.
  b = image;
  put16(b, 0x6E, static_cast<uint32_t>(b.size() - 1));
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(strcmp(a.strings().name, "--N/A--") == 0);
}

void test_iio_index() {
  std::vector<uint8_t> image = full_image();
  AmdAtomImage a;
  CHECK(a.open(view(image)) == AtomError::None);
  CHECK(a.iio_program_count() == 2);
  CHECK(a.iio_index_complete());
  const AtomTable t = a.data_table(data::kIndirectIOAccess);
  CHECK(a.iio_program(0x01) == t.offset + 4 + 2);
  CHECK(a.iio_program(0x81) == t.offset + 4 + 8 + 2);
  CHECK(a.iio_program(0x02) == 0);
  CHECK(a.iio_end() == t.offset + t.size);
  // An unknown op in the second program stops the indexing; the first program stays.
  std::vector<uint8_t> b = image;
  b[t.offset + 4 + 8 + 2] = 10;
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(a.iio_program_count() == 1 && !a.iio_index_complete());
  CHECK(a.iio_program(0x81) == 0);
  // A program without END runs off the table: not indexed.
  b = image;
  put16(b, t.offset, 4 + 8 + 4);
  CHECK(a.open(view(b)) == AtomError::None);
  CHECK(a.iio_program(0x01) != 0 && a.iio_program(0x81) == 0 && !a.iio_index_complete());
}

// Every truncated prefix and every single-bit flip: open() never reads outside the view, and everything it reports stays inside it.
void exercise(const AmdAtomImage& a, size_t size) {
  for (uint32_t i = 0; i < 256; ++i) {
    const AtomTable c = a.command_table(i);
    if (c.present()) CHECK(uint64_t{c.offset} + c.size <= size && c.size >= 6);
    const AtomTable d = a.data_table(i);
    if (d.present()) CHECK(uint64_t{d.offset} + d.size <= size && d.size >= 4);
    if (a.iio_program(static_cast<uint8_t>(i))) CHECK(a.iio_program(static_cast<uint8_t>(i)) < a.iio_end() && a.iio_end() <= size);
  }
  CHECK(strlen(a.strings().name) < 64 && strlen(a.strings().part_number) <= 43 && strlen(a.strings().version) <= 32);
}

void test_fuzz() {
  const std::vector<uint8_t> image = full_image();
  for (size_t n = 0; n <= image.size(); ++n) {
    std::vector<uint8_t> prefix(image.begin(), image.begin() + n);   // its own allocation: ASan sees any read past n
    AmdAtomImage a;
    const AtomError e = a.open(view(prefix));
    if (n < AmdAtomImage::kMinBytes) CHECK(e == AtomError::TooShort);
    if (e == AtomError::None) exercise(a, prefix.size());
  }
  uint32_t accepted = 0;
  for (size_t bit = 0; bit < image.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = image;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage a;
    if (a.open(view(flipped)) == AtomError::None) {
      ++accepted;
      exercise(a, flipped.size());
    }
  }
  CHECK(accepted > 0);
}

}  // namespace

int main() {
  test_validate();
  test_open_and_tables();
  test_pci_code_type();
  test_strings();
  test_iio_index();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomImageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomImageTest: all passed\n");
  return 0;
}
