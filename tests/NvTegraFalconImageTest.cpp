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

// Host test of the Falcon engine image parser (Tegra.md 8.2): the bin header, the OS header, VIC's FCE words and the RISC-V descriptor; every
// rule it checks; every truncated prefix and every single-bit flip of valid images, each in a heap block of exactly its size (ASan catches a read
// past it), with the invariants every accepted image must keep.
//
// Run: tests/run_host_tests.sh NvTegraFalconImageTest
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeNvTegraFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFalconImage.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Error = NvTegraFalconImageError;

struct Exact {
  std::unique_ptr<uint8_t[]> bytes;
  uint64_t size;
  Exact(const std::vector<uint8_t>& v, uint64_t n) : bytes(new uint8_t[n ? n : 1]), size(n) {
    for (uint64_t i = 0; i < n; ++i) bytes[i] = v[i];
  }
  ConstByteView view() const { return ConstByteView(bytes.get(), size); }
};

Error parse(const std::vector<uint8_t>& v, bool vic, NvTegraFalconImage* out, uint64_t n = UINT64_MAX) {
  Exact e(v, n == UINT64_MAX ? v.size() : n);
  return parse_falcon_image(e.view(), vic, out);
}

constexpr uint64_t round256(uint64_t v) { return (v + 255) & ~uint64_t{255}; }

// What every accepted image must satisfy, whatever its bytes.
bool sane(const NvTegraFalconImage& image, uint64_t file_bytes) {
  bool ok = image.load_bytes >= file_bytes && image.code.size != 0 && (image.bin_data_offset & 255) == 0;
  ok &= uint64_t{image.bin_data_offset} + image.code.offset + round256(image.code.size) <= image.load_bytes;
  ok &= uint64_t{image.bin_data_offset} + image.data.offset + round256(image.data.size) <= image.load_bytes;
  ok &= uint64_t{image.bin_data_offset} + image.code.offset + image.code.size <= file_bytes;
  ok &= uint64_t{image.bin_data_offset} + image.data.offset + image.data.size <= file_bytes;
  if (image.fce_present) ok &= image.fce_size != 0 && uint64_t{image.fce_data_offset} + image.fce_size <= file_bytes && (image.fce_data_offset & 255) == 0;
  return ok;
}

void test_valid() {
  NvTegraFalconImage image;
  const std::vector<uint8_t> vic = make_falcon_image();
  CHECK(parse(vic, true, &image) == Error::None);
  CHECK(image.bin_data_offset == 0x100);
  CHECK(image.code.offset == 0 && image.code.size == 0x180 && image.data.offset == 0x200 && image.data.size == 0x300);
  CHECK(image.fce_present && image.fce_size == 0x40 && image.fce_data_offset == 0x700 && !image.new_vic_firmware);
  CHECK(image.load_bytes == 0x800);   // the file (0x740) rounded to whole chunks
  CHECK(sane(image, vic.size()));

  // A non-VIC image has no FCE words (words 6 and 7 are not read).
  FalconImageLayout plain;
  plain.vic = false;
  CHECK(parse(make_falcon_image(plain), false, &image) == Error::None);
  CHECK(!image.fce_present && image.bin_data_offset == 0x100 && image.load_bytes == 0x600);
  // The second magic, and padding past the size field.
  plain.magic = 0x10fe;
  plain.padding = 13;
  CHECK(parse(make_falcon_image(plain), false, &image) == Error::None);
  CHECK(image.load_bytes == 0x700);   // 0x60d rounded up

  // New VIC firmware: FCE data offset 0 or 0xa5a5a5a5.
  for (const uint32_t none : {0u, 0xa5a5a5a5u}) {
    FalconImageLayout l;
    l.fce_data = none;
    CHECK(parse(make_falcon_image(l), true, &image) == Error::None);
    CHECK(!image.fce_present && image.new_vic_firmware);
  }
  // A section whose last chunk runs past the file: load_bytes covers the chunk.
  FalconImageLayout tail;
  tail.vic = false;
  tail.data_size = 0x2f1;   // ends at 0x5f1, its last chunk at 0x600
  std::vector<uint8_t> t = make_falcon_image(tail);
  CHECK(t.size() == 0x5f1);
  CHECK(parse(t, false, &image) == Error::None && image.load_bytes == 0x600);
}

void test_refusals() {
  NvTegraFalconImage image;
  FalconImageLayout l;
  l.magic = 0x10df;
  CHECK(parse(make_falcon_image(l), true, &image) == Error::BadMagic);
  l = FalconImageLayout();
  l.version = 2;
  CHECK(parse(make_falcon_image(l), true, &image) == Error::BadVersion);
  // The size field larger than the file.
  std::vector<uint8_t> v = make_falcon_image();
  put_le32(v, 8, static_cast<uint32_t>(v.size() + 1));
  CHECK(parse(v, true, &image) == Error::BadSize);
  // The OS header outside, the payload outside, a payload not 256-byte aligned.
  v = make_falcon_image();
  put_le32(v, 12, static_cast<uint32_t>(v.size() - 8));
  CHECK(parse(v, true, &image) == Error::BadOsHeader);
  v = make_falcon_image();
  put_le32(v, 20, static_cast<uint32_t>(v.size()));
  CHECK(parse(v, true, &image) == Error::BadOsHeader);
  v = make_falcon_image();
  put_le32(v, 16, 0x104);
  CHECK(parse(v, true, &image) == Error::BadOsHeader);
  // Code past the end, data past the end, no code, offsets that would wrap.
  l = FalconImageLayout();
  l.code_size = 0x641;
  v = make_falcon_image(l);
  put_le32(v, 0x44, 0x641);
  CHECK(parse(v, true, &image) == Error::BadSection);
  v = make_falcon_image();
  put_le32(v, 0x4c, 0x441);   // data_size: ends at 0x741, past the size field (0x740)
  CHECK(parse(v, true, &image) == Error::BadSection);
  v = make_falcon_image();
  put_le32(v, 0x44, 0);
  CHECK(parse(v, true, &image) == Error::BadSection);
  v = make_falcon_image();
  put_le32(v, 0x40, 0xFFFFFF00u);
  CHECK(parse(v, true, &image) == Error::BadSection);
  // FCE: header outside, size outside, size 0, data not aligned.
  v = make_falcon_image();
  put_le32(v, 24, static_cast<uint32_t>(v.size() - 4));
  CHECK(parse(v, true, &image) == Error::BadFce);
  v = make_falcon_image();
  put_le32(v, 0x68, 0x41);
  CHECK(parse(v, true, &image) == Error::BadFce);
  v = make_falcon_image();
  put_le32(v, 0x68, 0);
  CHECK(parse(v, true, &image) == Error::BadFce);
  l = FalconImageLayout();
  l.fce_data = 0x710;
  l.fce_size = 0x20;
  CHECK(parse(make_falcon_image(l), true, &image) == Error::BadFce);
  // The same bytes read as a non-VIC image are fine (the FCE words are not part of it).
  CHECK(parse(make_falcon_image(l), false, &image) == Error::None);
}

void test_truncation_and_flips() {
  for (const bool vic : {true, false}) {
    FalconImageLayout l;
    l.vic = vic;
    const std::vector<uint8_t> v = make_falcon_image(l);
    uint32_t accepted = 0;
    for (uint64_t n = 0; n < v.size(); ++n) {
      NvTegraFalconImage image;
      const Error e = parse(v, vic, &image, n);
      CHECK(e != Error::None);   // shorter than the size field
      accepted += e == Error::None;
    }
    CHECK(accepted == 0);
    uint32_t flips_accepted = 0, flips_refused = 0;
    for (uint64_t bit = 0; bit < v.size() * 8; ++bit) {
      std::vector<uint8_t> f = v;
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      NvTegraFalconImage image;
      if (parse(f, vic, &image) == Error::None) {
        ++flips_accepted;
        CHECK(sane(image, f.size()));
      } else {
        ++flips_refused;
      }
    }
    // Every flip of the magic's low bytes, the version and the size field is refused; the payload bytes are not checked at all.
    CHECK(flips_refused >= 16 + 32);
    CHECK(flips_accepted >= (v.size() - 0x100) * 8);
  }
}

void test_riscv_descriptor() {
  NvTegraFalconImage image;
  const std::vector<uint8_t> d = make_riscv_descriptor(0x1000, 0x800, 0x0, 0x1000);
  Exact e(d, d.size());
  CHECK(parse_riscv_descriptor(e.view(), 0x1800, &image) == Error::None);
  CHECK(image.bin_data_offset == 0 && image.code.offset == 0 && image.code.size == 0x1000 && image.data.offset == 0x1000 && image.data.size == 0x800);
  CHECK(image.new_vic_firmware && !image.fce_present && image.load_bytes == 0x1800);
  // Sections outside the image; no code; an empty image.
  CHECK(parse_riscv_descriptor(e.view(), 0x17ff, &image) == Error::BadDescriptor);
  const std::vector<uint8_t> none = make_riscv_descriptor(0, 0, 0, 0);
  Exact n(none, none.size());
  CHECK(parse_riscv_descriptor(n.view(), 0x1800, &image) == Error::BadDescriptor);
  CHECK(parse_riscv_descriptor(e.view(), 0, &image) == Error::BadSize);
  const std::vector<uint8_t> wrap = make_riscv_descriptor(0xFFFFFF00u, 0x200, 0, 0x100);
  Exact w(wrap, wrap.size());
  CHECK(parse_riscv_descriptor(w.view(), 0x1800, &image) == Error::BadDescriptor);
  // Every truncation is refused; every flip is refused or sane.
  for (uint64_t len = 0; len < d.size(); ++len) {
    Exact t(d, len);
    CHECK(parse_riscv_descriptor(t.view(), 0x1800, &image) == Error::Truncated);
  }
  for (uint64_t bit = 0; bit < d.size() * 8; ++bit) {
    std::vector<uint8_t> f = d;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Exact x(f, f.size());
    if (parse_riscv_descriptor(x.view(), 0x1800, &image) == Error::None) CHECK(sane(image, 0x1800));
  }
}

}  // namespace

int main() {
  test_valid();
  test_refusals();
  test_truncation_and_flips();
  test_riscv_descriptor();
  for (uint32_t e = 0; e <= static_cast<uint32_t>(Error::BadDescriptor); ++e) CHECK(falcon_image_error_name(static_cast<Error>(e))[0] != '?');
  if (g_failed) {
    printf("NvTegraFalconImageTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvTegraFalconImageTest: all passed\n");
  return 0;
}
