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

// Radeon firmware files (RadeonKmsCore/AmdRadeonFirmware) against docs/Hardware/AMD/RadeonKmsCore.md section 8: the common header and
// every extension, truncations and bit flips of made-up files, the UVD choice, version and session count, the VCE markers, and the
// legacy microcode sizes.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFirmware.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put32(std::vector<uint8_t>& file, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) file[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put16(std::vector<uint8_t>& file, size_t at, uint16_t value) {
  file[at] = static_cast<uint8_t>(value);
  file[at + 1] = static_cast<uint8_t>(value >> 8);
}

// A new-format file: 0x100-byte header area, microcode after it, and an MC I/O debug array of two pairs after that.
std::vector<uint8_t> make_file(uint32_t version, uint32_t extension_words, const uint32_t* extension) {
  std::vector<uint8_t> file(0x100 + 0x40 + 16, 0);
  put32(file, 0, static_cast<uint32_t>(file.size()));
  put32(file, 4, 0x100);
  put16(file, 8, 1);
  put16(file, 10, 0);
  put16(file, 12, 4);
  put16(file, 14, 2);
  put32(file, 16, version);
  put32(file, 20, 0x40);
  put32(file, 24, 0x100);
  put32(file, 28, 0xdeadbeef);
  for (uint32_t i = 0; i < extension_words; ++i) put32(file, 32 + 4 * i, extension[i]);
  for (uint32_t i = 0; i < 0x40; ++i) file[0x100 + i] = static_cast<uint8_t>(i);
  put32(file, 0x140, 0x9c8);
  put32(file, 0x144, 0x11);
  put32(file, 0x148, 0x9cc);
  put32(file, 0x14c, 0x22);
  return file;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void headers() {
  const uint32_t mc_ext[] = {16, 0x140};
  std::vector<uint8_t> mc = make_file(0x01020304, 2, mc_ext);
  FirmwareHeader h;
  CHECK(parse_firmware_header(view(mc), FirmwareKind::Mc, &h) == FirmwareStatus::Ok);
  CHECK(h.total_bytes == mc.size() && h.header_bytes == 0x100 && h.header_major == 1 && h.ip_major == 4 && h.ip_minor == 2 &&
        h.microcode_version == 0x01020304 && h.microcode_bytes == 0x40 && h.microcode_offset == 0x100 && h.crc32 == 0xdeadbeef);
  CHECK(h.io_debug_bytes == 16 && h.io_debug_offset == 0x140 && firmware_io_debug_count(h) == 2);
  uint32_t reg = 0, value = 0;
  CHECK(firmware_io_debug_pair(view(mc), h, 1, &reg, &value) && reg == 0x9cc && value == 0x22);
  CHECK(!firmware_io_debug_pair(view(mc), h, 2, &reg, &value));
  ConstByteView microcode;
  CHECK(firmware_microcode(view(mc), h, &microcode) && microcode.size() == 0x40 && microcode[0x3f] == 0x3f);

  const uint32_t smc_ext[] = {0x20000};
  CHECK(parse_firmware_header(view(make_file(1, 1, smc_ext)), FirmwareKind::Smc, &h) == FirmwareStatus::Ok && h.start_address == 0x20000);
  const uint32_t gfx_ext[] = {7, 0x10, 0x20};
  CHECK(parse_firmware_header(view(make_file(1, 3, gfx_ext)), FirmwareKind::Gfx, &h) == FirmwareStatus::Ok && h.feature_version == 7 &&
        h.jump_table_offset == 0x10 && h.jump_table_size == 0x20);
  const uint32_t rlc_ext[] = {3, 0x30, 0x40, 0x50, 0x60};
  CHECK(parse_firmware_header(view(make_file(1, 5, rlc_ext)), FirmwareKind::Rlc, &h) == FirmwareStatus::Ok && h.feature_version == 3 &&
        h.save_restore_offset == 0x30 && h.clear_state_offset == 0x40 && h.scratch_locations == 0x50 && h.master_packet_offset == 0x60);
  const uint32_t sdma_ext[] = {9, 8, 0x70, 0x80};
  CHECK(parse_firmware_header(view(make_file(1, 4, sdma_ext)), FirmwareKind::Sdma, &h) == FirmwareStatus::Ok && h.feature_version == 9 &&
        h.change_version == 8 && h.jump_table_offset == 0x70 && h.jump_table_size == 0x80);

  // The total-size rule.
  std::vector<uint8_t> longer = mc;
  longer.push_back(0);
  CHECK(parse_firmware_header(view(longer), FirmwareKind::Common, &h) == FirmwareStatus::SizeMismatch);
  // Regions outside the file.
  std::vector<uint8_t> bad = mc;
  put32(bad, 24, 0xfffffff0);
  CHECK(parse_firmware_header(view(bad), FirmwareKind::Common, &h) == FirmwareStatus::OutsideFile);
  bad = mc;
  put32(bad, 20, static_cast<uint32_t>(mc.size()));
  CHECK(parse_firmware_header(view(bad), FirmwareKind::Common, &h) == FirmwareStatus::OutsideFile);
  bad = mc;
  put32(bad, 32, 0xffffffff);
  CHECK(parse_firmware_header(view(bad), FirmwareKind::Mc, &h) == FirmwareStatus::OutsideFile);
  CHECK(parse_firmware_header(view(bad), FirmwareKind::Common, &h) == FirmwareStatus::Ok);   // the common reader ignores the extension

  // Truncation: every length below the header of the kind is Truncated; every other short length a size mismatch.
  for (size_t length = 0; length < mc.size(); ++length) {
    const FirmwareStatus status = parse_firmware_header(ConstByteView(mc.data(), length), FirmwareKind::Mc, &h);
    CHECK(status == (length < 40 ? FirmwareStatus::Truncated : FirmwareStatus::SizeMismatch));
  }
  // Bit flips: always an answer, and the regions of an accepted header lie inside the file.
  for (size_t byte = 0; byte < 64; ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = mc;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      if (parse_firmware_header(view(flipped), FirmwareKind::Mc, &h) == FirmwareStatus::Ok) {
        CHECK(firmware_microcode(view(flipped), h, &microcode));
        for (uint32_t i = 0; i < firmware_io_debug_count(h); ++i) CHECK(firmware_io_debug_pair(view(flipped), h, i, &reg, &value));
      }
    }
  }
  CHECK(firmware_status_name(FirmwareStatus::SizeMismatch)[0] == 't');
}

void uvd() {
  CHECK(strcmp(uvd_firmware_files(Family::RV635).legacy, "radeon/R600_uvd.bin") == 0 && !uvd_firmware_files(Family::RV635).new_format);
  CHECK(strcmp(uvd_firmware_files(Family::RS880).legacy, "radeon/RS780_uvd.bin") == 0);
  CHECK(strcmp(uvd_firmware_files(Family::RV770).legacy, "radeon/RV770_uvd.bin") == 0);
  CHECK(strcmp(uvd_firmware_files(Family::RV740).legacy, "radeon/RV710_uvd.bin") == 0);
  CHECK(strcmp(uvd_firmware_files(Family::Hemlock).legacy, "radeon/CYPRESS_uvd.bin") == 0);
  CHECK(strcmp(uvd_firmware_files(Family::Cayman).legacy, "radeon/SUMO_uvd.bin") == 0);
  CHECK(strcmp(uvd_firmware_files(Family::Oland).legacy, "radeon/TAHITI_uvd.bin") == 0);
  CHECK(strcmp(uvd_firmware_files(Family::Mullins).new_format, "radeon/bonaire_uvd.bin") == 0 &&
        strcmp(uvd_firmware_files(Family::Mullins).legacy, "radeon/BONAIRE_uvd.bin") == 0);
  CHECK(!uvd_firmware_files(Family::R600).legacy && !uvd_firmware_files(Family::Hainan).legacy && !uvd_firmware_files(Family::RV515).legacy);

  const std::vector<uint8_t> legacy(0x1000, 0xaa);
  std::vector<uint8_t> modern = make_file((1u << 24) | (0x37u << 8) | 0x04, 0, nullptr);
  modern.resize(0x400);
  put32(modern, 0, 0x400);
  put32(modern, 20, 0x100);
  UvdFirmware fw;
  CHECK(select_uvd_firmware(Family::Bonaire, view(modern), view(legacy), &fw));
  CHECK(fw.new_format && fw.image.size() == 0x400 && fw.version_major == 1 && fw.version_minor == 0x37 && fw.family_id == 4 && fw.max_sessions == 30);
  put32(modern, 16, (1u << 24) | (0x36u << 8));
  CHECK(select_uvd_firmware(Family::Bonaire, view(modern), view(legacy), &fw) && fw.max_sessions == 10);
  put32(modern, 16, (0u << 24) | (0x40u << 8));
  CHECK(select_uvd_firmware(Family::Bonaire, view(modern), view(legacy), &fw) && fw.max_sessions == 10);
  // A header whose total size lies: the old file.
  put32(modern, 0, 0x401);
  CHECK(select_uvd_firmware(Family::Bonaire, view(modern), view(legacy), &fw) && !fw.new_format && fw.image.size() == 0x1000 && fw.max_sessions == 10);
  // Missing new file: the old one; neither: refused.
  CHECK(select_uvd_firmware(Family::Kaveri, ConstByteView(), view(legacy), &fw) && !fw.new_format);
  CHECK(!select_uvd_firmware(Family::Kaveri, ConstByteView(), ConstByteView(), &fw));
  // A family without a new format ignores a new file.
  put32(modern, 0, 0x400);
  CHECK(select_uvd_firmware(Family::Tahiti, view(modern), view(legacy), &fw) && !fw.new_format);
  CHECK(!select_uvd_firmware(Family::Hainan, ConstByteView(), view(legacy), &fw));
  // Too short to hold the cache window start.
  const std::vector<uint8_t> tiny(0x200, 0);
  CHECK(!select_uvd_firmware(Family::Tahiti, ConstByteView(), view(tiny), &fw));
}

std::vector<uint8_t> vce_image(const std::string& text) {
  std::vector<uint8_t> image(64, 0x90);
  image.insert(image.end(), text.begin(), text.end());
  image.resize(image.size() + 32, 0);
  return image;
}

void vce() {
  CHECK(strcmp(vce_firmware_file(Family::Aruba), "radeon/TAHITI_vce.bin") == 0 && strcmp(vce_firmware_file(Family::Hawaii), "radeon/BONAIRE_vce.bin") == 0);
  CHECK(!vce_firmware_file(Family::Oland) && !vce_firmware_file(Family::Cayman));
  VceVersion v;
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,40.2.2]..[ATI LIB=VCEFWSTATS,3]")), &v) == VceStatus::Ok);
  CHECK(v.firmware == 0x28020200 && v.feedback == 3);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFWSTATS,12] [ATI LIB=VCEFW,50.00.01]")), &v) == VceStatus::Ok && v.firmware == 0x32000100 &&
        v.feedback == 12);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,50.1.2][ATI LIB=VCEFWSTATS,0]")), &v) == VceStatus::Ok);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,50.1.3][ATI LIB=VCEFWSTATS,0]")), &v) == VceStatus::Unsupported && v.firmware == 0x32010300);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFWSTATS,0]")), &v) == VceStatus::NoVersionMarker);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,40.2.2]")), &v) == VceStatus::NoFeedbackMarker);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,40.2]")), &v) == VceStatus::Malformed);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,400.2.2]")), &v) == VceStatus::Malformed);
  CHECK(parse_vce_version(view(vce_image("[ATI LIB=VCEFW,40.2.2][ATI LIB=VCEFWSTATS,x]")), &v) == VceStatus::Malformed);
  CHECK(parse_vce_version(ConstByteView(), &v) == VceStatus::NoVersionMarker);
  // The marker cut at every length, at the very end of the image: never a read beyond it.
  const std::string full = "[ATI LIB=VCEFW,40.2.2][ATI LIB=VCEFWSTATS,3]";
  for (size_t length = 0; length < full.size(); ++length) {
    std::vector<uint8_t> image(full.begin(), full.begin() + length);
    CHECK(parse_vce_version(view(image), &v) != VceStatus::Ok);
  }
}

void legacy_sizes() {
  CHECK(legacy_microcode_sizes(Family::RV670, MicrocodeKind::Pfp).accepts(576 * 4) && legacy_microcode_sizes(Family::RS880, MicrocodeKind::Me).accepts(1792 * 4));
  CHECK(legacy_microcode_sizes(Family::RV740, MicrocodeKind::Pfp).accepts(848 * 4) && legacy_microcode_sizes(Family::RV740, MicrocodeKind::Me).accepts(1360 * 4));
  CHECK(legacy_microcode_sizes(Family::Sumo2, MicrocodeKind::Pfp).accepts(1120 * 4) && legacy_microcode_sizes(Family::Caicos, MicrocodeKind::Me).accepts(1376 * 4));
  CHECK(legacy_microcode_sizes(Family::Aruba, MicrocodeKind::Pfp).accepts(2176 * 4) && legacy_microcode_sizes(Family::Hainan, MicrocodeKind::Me).accepts(2144 * 4));
  CHECK(legacy_microcode_sizes(Family::Oland, MicrocodeKind::Ce).accepts(2144 * 4) && !legacy_microcode_sizes(Family::Cayman, MicrocodeKind::Ce).exists());
  CHECK(legacy_microcode_sizes(Family::Kaveri, MicrocodeKind::Mec).accepts(4192 * 4) && !legacy_microcode_sizes(Family::Tahiti, MicrocodeKind::Mec).exists());
  CHECK(legacy_microcode_sizes(Family::Hawaii, MicrocodeKind::Sdma).accepts(1050 * 4));
  CHECK(legacy_microcode_sizes(Family::R600, MicrocodeKind::Rlc).accepts(768 * 4) && legacy_microcode_sizes(Family::RV770, MicrocodeKind::Rlc).accepts(1024 * 4) &&
        legacy_microcode_sizes(Family::Cedar, MicrocodeKind::Rlc).accepts(768 * 4) && legacy_microcode_sizes(Family::Cayman, MicrocodeKind::Rlc).accepts(1024 * 4) &&
        legacy_microcode_sizes(Family::Aruba, MicrocodeKind::Rlc).accepts(1536 * 4) && legacy_microcode_sizes(Family::Verde, MicrocodeKind::Rlc).accepts(2048 * 4) &&
        legacy_microcode_sizes(Family::Hawaii, MicrocodeKind::Rlc).accepts(2048 * 4) && legacy_microcode_sizes(Family::Mullins, MicrocodeKind::Rlc).accepts(2560 * 4));
  CHECK(!legacy_microcode_sizes(Family::R420, MicrocodeKind::Rlc).exists());
  const MicrocodeSizes tahiti_mc = legacy_microcode_sizes(Family::Tahiti, MicrocodeKind::Mc);
  CHECK(tahiti_mc.accepts(7769 * 4) && tahiti_mc.accepts(7808 * 4) && !tahiti_mc.accepts(7775 * 4) && !tahiti_mc.accepts(0));
  CHECK(legacy_microcode_sizes(Family::Turks, MicrocodeKind::Mc).accepts(6024 * 4) && legacy_microcode_sizes(Family::Hainan, MicrocodeKind::Mc).accepts(7863 * 4));
  CHECK(!legacy_microcode_sizes(Family::Kabini, MicrocodeKind::Mc).exists() && !legacy_microcode_sizes(Family::Cedar, MicrocodeKind::Mc).exists());
  const MicrocodeSizes rv770_smc = legacy_microcode_sizes(Family::RV770, MicrocodeKind::Smc);
  CHECK(rv770_smc.accepts(0x410d) && rv770_smc.accepts(0x4110) && rv770_smc.start == 0x100);
  CHECK(legacy_microcode_sizes(Family::Hemlock, MicrocodeKind::Smc).accepts(0x61f8));
  CHECK(legacy_microcode_sizes(Family::Hainan, MicrocodeKind::Smc).start == 0x10000 && legacy_microcode_sizes(Family::Hawaii, MicrocodeKind::Smc).start == 0x20000);
  CHECK(!legacy_microcode_sizes(Family::Kaveri, MicrocodeKind::Smc).exists() && !legacy_microcode_sizes(Family::Palm, MicrocodeKind::Smc).exists());
}

}  // namespace

int main() {
  headers();
  uvd();
  vce();
  legacy_sizes();
  if (g_failed) {
    printf("AmdRadeonFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonFirmwareTest: all passed\n");
  return 0;
}
