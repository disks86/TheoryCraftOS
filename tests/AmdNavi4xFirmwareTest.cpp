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

// Host test of the GC 12 firmware headers (docs/Hardware/AMD/Navi4x.md section 8.1): RS64 (graphics v2.0), MES v1.0, IMU v1.0, SDMA v3.0
// and RLC v2.0..v2.2, built byte by byte here. Every parser is run on every truncation of each image and on every single-bit flip of
// its header; a result is either an error or views that lie inside the file (ASan checks the reads).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xFirmware.hpp"

using namespace hardware::amd_navi4x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct Builder {
  std::vector<uint8_t> bytes;
  void u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  void u16(uint16_t v) {
    bytes.push_back(static_cast<uint8_t>(v));
    bytes.push_back(static_cast<uint8_t>(v >> 8));
  }
  void set32(size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  // The 32-byte common header; the total size is patched by finish().
  void common(uint16_t major, uint16_t minor, uint32_t ucode_version, uint32_t ucode_size, uint32_t ucode_offset) {
    u32(0);
    u32(0x100);
    u16(major);
    u16(minor);
    u16(12);
    u16(0);
    u32(ucode_version);
    u32(ucode_size);
    u32(ucode_offset);
    u32(0xC0FFEE);
  }
  void pad_to(size_t size, uint8_t fill = 0) {
    while (bytes.size() < size) bytes.push_back(fill);
  }
  void pattern(size_t at, size_t count, uint8_t seed) {
    pad_to(at + count);
    for (size_t i = 0; i < count; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
  void finish() { set32(0, static_cast<uint32_t>(bytes.size())); }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

bool inside(ConstByteView file, ConstByteView part) {
  if (part.size() == 0) return true;
  return part.data() >= file.data() && part.data() + part.size() <= file.data() + file.size();
}

// Runs `parse` on every truncation and every header bit flip. A successful parse must give views inside the (modified) file.
template <class Image, class Parse, class Views>
void fuzz(const std::vector<uint8_t>& good, Parse parse, Views views, size_t header_bytes) {
  for (size_t length = 0; length < good.size(); ++length) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + static_cast<long>(length));
    Image image;
    const ConstByteView view(cut.data(), cut.size());
    CHECK(parse(view, &image) != HeaderError::None);   // the total size no longer matches
  }
  for (size_t bit = 0; bit < header_bytes * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Image image;
    const ConstByteView view(flipped.data(), flipped.size());
    if (parse(view, &image) == HeaderError::None) CHECK(views(view, image));
  }
}

std::vector<uint8_t> make_rs64() {
  Builder b;
  b.common(2, 0, 0x1234, 0x40, 0x100);
  b.u32(77);       // feature version
  b.u32(0x40);     // code size
  b.u32(0x100);    // code offset
  b.u32(0x20);     // data size
  b.u32(0x140);    // data offset
  b.u32(0x3000);   // start lo
  b.u32(0x1);      // start hi
  b.pattern(0x100, 0x40, 1);
  b.pattern(0x140, 0x20, 0x80);
  b.finish();
  return b.bytes;
}

std::vector<uint8_t> make_mes() {
  Builder b;
  b.common(1, 0, 0x55, 0x40, 0x100);
  b.u32(0x8D);     // code version
  b.u32(0x40);     // code size
  b.u32(0x100);    // code offset
  b.u32(0x8E);     // data version
  b.u32(0x30);     // data size
  b.u32(0x140);    // data offset
  b.u32(0x4000);   // code start lo
  b.u32(0x2);      // code start hi
  b.u32(0x8000);   // data start lo
  b.u32(0x3);      // data start hi
  b.pattern(0x100, 0x40, 3);
  b.pattern(0x140, 0x30, 0x90);
  b.finish();
  return b.bytes;
}

std::vector<uint8_t> make_imu() {
  Builder b;
  b.common(1, 0, 0xABCD, 0x60, 0x100);
  b.u32(0x40);       // IRAM size
  b.u32(0xDEAD);     // IRAM offset (ignored: the IRAM is at the common offset)
  b.u32(0x20);       // DRAM size
  b.u32(0xBEEF);     // DRAM offset (ignored: right after the IRAM)
  b.pattern(0x100, 0x60, 5);
  b.finish();
  return b.bytes;
}

std::vector<uint8_t> make_sdma() {
  Builder b;
  b.common(3, 0, 0x7966358, 0x80, 0x100);
  b.u32(9);        // feature version
  b.u32(0x100);    // code offset
  b.u32(0x80);     // code size
  b.pattern(0x100, 0x80, 7);
  b.finish();
  return b.bytes;
}

std::vector<uint8_t> make_rlc(uint16_t minor) {
  Builder b;
  b.common(2, minor, 0x99, 0x40, 0x200);
  const uint32_t fields[kRlcV20Fields] = {
      11,                        // feature version
      0x10, 0x8,                 // jt offset, size
      0x20, 0x30, 0x40,          // save/restore, clear-state descriptor, scratch locations
      0x50, 0x60, 0x70, 0x80,    // restore list size, format start, separate start, starting offsets
      0x10, 0x240,               // reg_list_format size, offset
      0x8, 0x250,                // reg_list size, offset
      0, 0,                      // format separate (absent)
      0x4, 0x258,                // separate size, offset
  };
  for (uint32_t f : fields) b.u32(f);
  if (minor >= 1) {
    b.u32(0x33);   // direct register list length
    b.u32(1); b.u32(2); b.u32(0x10); b.u32(0x260);   // cntl
    b.u32(3); b.u32(4); b.u32(0x8); b.u32(0x270);    // gpm
    b.u32(5); b.u32(6); b.u32(0x0); b.u32(0x0);      // srm (absent)
  }
  if (minor >= 2) {
    b.u32(0x20); b.u32(0x280);   // IRAM
    b.u32(0x10); b.u32(0x2A0);   // DRAM
  }
  b.pattern(0x200, 0x40, 9);
  b.pattern(0x240, 0x80, 0x40);
  b.finish();
  return b.bytes;
}

void test_rs64() {
  const std::vector<uint8_t> bytes = make_rs64();
  const ConstByteView file(bytes.data(), bytes.size());
  Rs64Image image;
  CHECK(parse_rs64(file, &image) == HeaderError::None);
  CHECK(image.feature_version == 77 && image.header.ucode_version == 0x1234);
  CHECK(image.code.size() == 0x40 && image.code.data() == bytes.data() + 0x100 && image.code[0] == 1);
  CHECK(image.data.size() == 0x20 && image.data.data() == bytes.data() + 0x140 && image.data[0] == 0x80);
  CHECK(image.start_address == 0x100003000ull);
  // 8.3: PRGRM_CNTR_START = (hi << 30) | (lo >> 2), _HI = hi >> 2.
  const StartAddress s = rs64_start_registers(image.start_address);
  CHECK(s.lo_register == ((1u << 30) | (0x3000u >> 2)) && s.hi_register == 0);
  CHECK(rs64_start_registers(0x0000000C00004000ull).lo_register == ((0xCu << 30) | 0x1000) && rs64_start_registers(0x0000000C00004000ull).hi_register == 3);

  std::vector<uint8_t> minor1 = bytes;
  minor1[0x0A] = 1;
  CHECK(parse_rs64(ConstByteView(minor1.data(), minor1.size()), &image) == HeaderError::BadVersion);
  std::vector<uint8_t> past = bytes;
  past[0x2C] = 0x41;   // data offset 0x141: data runs past the end
  past[0x2D] = 0x01;
  CHECK(parse_rs64(ConstByteView(past.data(), past.size()), &image) == HeaderError::BadOffset);
  fuzz<Rs64Image>(bytes, parse_rs64, [](ConstByteView f, const Rs64Image& i) { return inside(f, i.code) && inside(f, i.data); }, 0x3C);
}

void test_mes() {
  const std::vector<uint8_t> bytes = make_mes();
  const ConstByteView file(bytes.data(), bytes.size());
  MesImage image;
  CHECK(parse_mes(file, &image) == HeaderError::None);
  CHECK(image.code_version == 0x8D && image.data_version == 0x8E);
  CHECK(image.code.size() == 0x40 && image.code[0] == 3 && image.data.size() == 0x30 && image.data[0] == 0x90);
  CHECK(image.code_start_address == 0x200004000ull && image.data_start_address == 0x300008000ull);
  std::vector<uint8_t> wrong = bytes;
  wrong[0x08] = 2;
  CHECK(parse_mes(ConstByteView(wrong.data(), wrong.size()), &image) == HeaderError::BadVersion);
  // The header ends inside the extension: the common header's size matches, but the file is too short for ten fields.
  Builder short_file;
  short_file.common(1, 0, 1, 0, 0x20);
  short_file.u32(1);
  short_file.finish();
  CHECK(parse_mes(short_file.view(), &image) == HeaderError::Truncated);
  fuzz<MesImage>(bytes, parse_mes, [](ConstByteView f, const MesImage& i) { return inside(f, i.code) && inside(f, i.data); }, 0x48);
}

void test_imu() {
  const std::vector<uint8_t> bytes = make_imu();
  const ConstByteView file(bytes.data(), bytes.size());
  ImuImage image;
  CHECK(parse_imu(file, &image) == HeaderError::None);
  CHECK(image.version == 0xABCD);
  CHECK(image.iram.size() == 0x40 && image.iram.data() == bytes.data() + 0x100);
  CHECK(image.dram.size() == 0x20 && image.dram.data() == bytes.data() + 0x140);
  // The DRAM must end inside the file.
  std::vector<uint8_t> big = bytes;
  big[0x28] = 0x40;   // DRAM size 0x40: 0x140 + 0x40 > 0x160
  CHECK(parse_imu(ConstByteView(big.data(), big.size()), &image) == HeaderError::BadOffset);
  std::vector<uint8_t> odd = bytes;
  odd[0x20] = 0x3E;   // IRAM size not a whole number of dwords
  CHECK(parse_imu(ConstByteView(odd.data(), odd.size()), &image) == HeaderError::BadOffset);
  fuzz<ImuImage>(bytes, parse_imu, [](ConstByteView f, const ImuImage& i) { return inside(f, i.iram) && inside(f, i.dram); }, 0x30);
}

void test_sdma() {
  const std::vector<uint8_t> bytes = make_sdma();
  const ConstByteView file(bytes.data(), bytes.size());
  SdmaImage image;
  CHECK(parse_sdma(file, &image) == HeaderError::None);
  CHECK(image.feature_version == 9 && image.header.ucode_version == 0x7966358);
  CHECK(image.code.size() == 0x80 && image.code.data() == bytes.data() + 0x100 && image.code[0] == 7);
  std::vector<uint8_t> v2 = bytes;
  v2[0x08] = 2;
  CHECK(parse_sdma(ConstByteView(v2.data(), v2.size()), &image) == HeaderError::BadVersion);
  std::vector<uint8_t> empty = bytes;
  empty[0x28] = 0;   // code size 0
  CHECK(parse_sdma(ConstByteView(empty.data(), empty.size()), &image) == HeaderError::BadOffset);
  fuzz<SdmaImage>(bytes, parse_sdma, [](ConstByteView f, const SdmaImage& i) { return inside(f, i.code); }, 0x2C);
}

void test_rlc() {
  for (uint16_t minor = 0; minor <= 2; ++minor) {
    const std::vector<uint8_t> bytes = make_rlc(minor);
    const ConstByteView file(bytes.data(), bytes.size());
    RlcImage image;
    CHECK(parse_rlc(file, &image) == HeaderError::None);
    CHECK(image.minor == minor && image.feature_version == 11 && image.jt_offset == 0x10 && image.jt_size == 8);
    CHECK(image.save_and_restore_offset == 0x20 && image.clear_state_descriptor_offset == 0x30 && image.avail_scratch_ram_locations == 0x40);
    CHECK(image.reg_restore_list_size == 0x50 && image.reg_list_format_start == 0x60 && image.reg_list_format_separate_start == 0x70);
    CHECK(image.starting_offsets_start == 0x80);
    CHECK(image.code.size() == 0x40 && image.code.data() == bytes.data() + 0x200);
    CHECK(image.reg_list_format.size() == 0x10 && image.reg_list_format.data() == bytes.data() + 0x240);
    CHECK(image.reg_list.size() == 0x8 && image.reg_list.data() == bytes.data() + 0x250);
    CHECK(image.reg_list_format_separate.size() == 0 && image.reg_list_separate.size() == 4);
    if (minor >= 1) {
      CHECK(image.direct_reg_list_length == 0x33);
      CHECK(image.save_restore_cntl.version == 1 && image.save_restore_cntl.feature_version == 2 && image.save_restore_cntl.bytes.size() == 0x10);
      CHECK(image.save_restore_gpm.version == 3 && image.save_restore_gpm.bytes.data() == bytes.data() + 0x270);
      CHECK(image.save_restore_srm.version == 5 && image.save_restore_srm.bytes.size() == 0);
    } else {
      CHECK(image.direct_reg_list_length == 0 && image.save_restore_cntl.bytes.size() == 0);
    }
    if (minor >= 2) {
      CHECK(image.iram.size() == 0x20 && image.iram.data() == bytes.data() + 0x280);
      CHECK(image.dram.size() == 0x10 && image.dram.data() == bytes.data() + 0x2A0);
    } else {
      CHECK(image.iram.size() == 0 && image.dram.size() == 0);
    }
    fuzz<RlcImage>(bytes, parse_rlc,
                   [](ConstByteView f, const RlcImage& i) {
                     return inside(f, i.code) && inside(f, i.reg_list_format) && inside(f, i.reg_list) && inside(f, i.reg_list_format_separate) &&
                            inside(f, i.reg_list_separate) && inside(f, i.save_restore_cntl.bytes) && inside(f, i.save_restore_gpm.bytes) &&
                            inside(f, i.save_restore_srm.bytes) && inside(f, i.iram) && inside(f, i.dram);
                   },
                   minor == 0 ? 0x68 : minor == 1 ? 0x9C : 0xAC);
  }
  std::vector<uint8_t> v23 = make_rlc(2);
  v23[0x0A] = 3;   // v2.3 is not a GC 12 header
  RlcImage image;
  CHECK(parse_rlc(ConstByteView(v23.data(), v23.size()), &image) == HeaderError::BadVersion);
  std::vector<uint8_t> v1 = make_rlc(0);
  v1[0x08] = 1;
  CHECK(parse_rlc(ConstByteView(v1.data(), v1.size()), &image) == HeaderError::BadVersion);
  std::vector<uint8_t> list = make_rlc(1);
  list[0x50] = 0xFF;   // reg_list size 0xFF: past the end
  CHECK(parse_rlc(ConstByteView(list.data(), list.size()), &image) == HeaderError::BadOffset);
  // A v2.2 header cut right after the v2.1 part: the common size matches but the IRAM/DRAM fields are missing.
  Builder cut;
  cut.common(2, 2, 1, 0, 0x20);
  for (uint32_t i = 0; i < kRlcV20Fields + 13; ++i) cut.u32(0);
  cut.finish();
  CHECK(parse_rlc(cut.view(), &image) == HeaderError::Truncated);
}

void test_common_errors() {
  Rs64Image rs;
  CHECK(parse_rs64(ConstByteView(), &rs) == HeaderError::Truncated);
  std::vector<uint8_t> bytes = make_sdma();
  bytes.push_back(0);   // one byte more than the header says
  SdmaImage sdma;
  CHECK(parse_sdma(ConstByteView(bytes.data(), bytes.size()), &sdma) == HeaderError::SizeMismatch);
}

}  // namespace

int main() {
  test_rs64();
  test_mes();
  test_imu();
  test_sdma();
  test_rlc();
  test_common_errors();
  if (g_failed) {
    printf("AmdNavi4xFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xFirmwareTest: all passed\n");
  return 0;
}
