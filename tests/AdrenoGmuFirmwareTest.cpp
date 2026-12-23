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

// The firmware images of the Adreno GMU unit (AdrenoGmu/AdrenoGmuFirmware): lookup order, the SQE version word and checks (section 8.2), raw
// and block GMU images with metadata, memory requests and capabilities (section 8.4, Hfi.md 1 and 2), and every truncation and bit flip of a
// block image.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void block(Bytes& out, uint32_t address, uint32_t bytes, uint32_t type, uint32_t value, uint8_t fill = 0x11) {
  put32(out, address);
  put32(out, bytes);
  put32(out, type);
  put32(out, value);
  for (uint32_t i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(fill + i));
}
ConstByteView view(const Bytes& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }

void test_lookup() {
  drivertest::DmaArena arena;
  const uint8_t qcom[4] = {1, 2, 3, 4}, plain[4] = {5, 6, 7, 8};
  const driver::MemoryFirmwareSource::Image both[] = {{"a650_sqe.fw", ConstByteView(plain)}, {"qcom/a650_sqe.fw", ConstByteView(qcom)}};
  driver::MemoryFirmwareSource source{ArrayView<const driver::MemoryFirmwareSource::Image>(both)};
  ByteBuffer out(arena);
  uint32_t used = 9;
  CHECK(read_firmware(source, "a650_sqe.fw", out, &used) && used == 0 && out.view()[0] == 1);
  // Only the bare name: found second.
  const driver::MemoryFirmwareSource::Image bare[] = {{"a650_sqe.fw", ConstByteView(plain)}};
  driver::MemoryFirmwareSource bare_source{ArrayView<const driver::MemoryFirmwareSource::Image>(bare)};
  CHECK(read_firmware(bare_source, "a650_sqe.fw", out, &used) && used == 1 && out.view()[0] == 5);
  // A catalog name that already holds qcom/ (A722).
  const driver::MemoryFirmwareSource::Image a722[] = {{"qcom/gen71700_sqe.fw", ConstByteView(plain)}};
  driver::MemoryFirmwareSource a722_source{ArrayView<const driver::MemoryFirmwareSource::Image>(a722)};
  CHECK(read_firmware(a722_source, chip(0x43020100).sqe_firmware, out, &used) && used == 1);
  CHECK(!read_firmware(bare_source, "a630_sqe.fw", out));
  // A name too long for the "qcom/" prefix buffer is refused, not truncated.
  char long_name[200];
  for (char& c : long_name) c = 'a';
  CHECK(!read_firmware(bare_source, StringView(long_name, sizeof(long_name)), out));
}

Bytes sqe(uint32_t version_word, uint32_t patch_word, uint32_t extra_words = 4) {
  Bytes out;
  put32(out, 0xdeadbeef);
  put32(out, version_word);
  put32(out, 0x40000123);
  put32(out, patch_word);
  for (uint32_t i = 0; i < extra_words; ++i) put32(out, i);
  return out;
}

void test_sqe() {
  SqeImage image;
  const Bytes a650 = sqe((0x6dd << 12) | 0x095, 0);
  CHECK(parse_sqe(view(a650), &image) == SqeStatus::Ok);
  CHECK(image.firmware_id == 0x6dd && image.version == 0x095 && image.table_word == 0x40000123 && image.upload.size() == a650.size() - 4);
  CHECK(image.upload.data() == a650.data() + 4);
  CHECK(sqe_firmware_id_name(image.firmware_id) != nullptr && sqe_firmware_id_name(0x123) == nullptr);
  CHECK(check_sqe_version(chip(0x06050002), image) == SqeStatus::Ok);
  const Bytes old650 = sqe((0x6dd << 12) | 0x094, 0);
  CHECK(parse_sqe(view(old650), &image) == SqeStatus::Ok && check_sqe_version(chip(0x06050002), image) == SqeStatus::TooOld);
  // a630: (v & 0xf) == 0xa and (p & 0xf) >= 1, or (v & 0xfff) >= 0x190.
  const Bytes a630_new = sqe((0x6ee << 12) | 0x190, 0);
  CHECK(parse_sqe(view(a630_new), &image) == SqeStatus::Ok && check_sqe_version(chip(0x06030001), image) == SqeStatus::Ok && sqe_supports_where_am_i(image));
  const Bytes a630_patch = sqe((0x6ee << 12) | 0x18a, 1);
  CHECK(parse_sqe(view(a630_patch), &image) == SqeStatus::Ok && check_sqe_version(chip(0x06030001), image) == SqeStatus::Ok);
  const Bytes a630_unpatched = sqe((0x6ee << 12) | 0x18a, 0x10);
  CHECK(parse_sqe(view(a630_unpatched), &image) == SqeStatus::Ok && check_sqe_version(chip(0x06030001), image) == SqeStatus::TooOld);
  CHECK(!sqe_supports_where_am_i(image));
  const Bytes a630_old = sqe((0x6ee << 12) | 0x18f, 0xf);
  CHECK(parse_sqe(view(a630_old), &image) == SqeStatus::Ok && check_sqe_version(chip(0x06040001), image) == SqeStatus::TooOld);
  // a660, A7xx, A702, A8xx: always.
  const Bytes any = sqe(0, 0);
  CHECK(parse_sqe(view(any), &image) == SqeStatus::Ok);
  for (uint32_t id : {0x06060001u, 0x07000200u, 0x07030001u, 0x43050a01u, 0x44050001u}) CHECK(check_sqe_version(chip(id), image) == SqeStatus::Ok);
  // Another A6xx image name: refused.
  ChipInfo other = chip(0x06040001);
  other.sqe_firmware = "a640_sqe.fw";
  CHECK(check_sqe_version(other, image) == SqeStatus::NotForChip);
  // Malformed.
  CHECK(parse_sqe(ConstByteView(any.data(), 12), &image) == SqeStatus::Truncated);
  CHECK(parse_sqe(ConstByteView(any.data(), 17), &image) == SqeStatus::NotWords);
  CHECK(parse_sqe(ConstByteView(), &image) == SqeStatus::Truncated);
  for (uint64_t n = 0; n < any.size(); ++n) {
    const SqeStatus status = parse_sqe(ConstByteView(any.data(), n), &image);
    CHECK((status == SqeStatus::Ok) == (n >= 16 && n % 4 == 0));
  }
}

void test_raw_images() {
  AdrenoGmuImage image;
  const GmuLayout layout = gmu_layout(chip(0x06030001));
  Bytes raw(0x8000, 0x5a);
  CHECK(image.parse_raw(view(raw)) == GmuImageStatus::Ok && image.raw() && image.loadable_blocks() == 1);
  uint32_t visited = 0;
  CHECK(image.for_each_block(layout, [&](const GmuBlock& b) {
    ++visited;
    return b.target == GmuBlock::Target::Itcm && b.address == 0 && b.bytes == 0x8000 && b.payload.size() == 0x8000;
  }));
  CHECK(visited == 1);
  raw.push_back(0);
  raw.push_back(0);
  raw.push_back(0);
  raw.push_back(0);
  CHECK(image.parse_raw(view(raw)) == GmuImageStatus::TooLarge);
  CHECK(!image.for_each_block(layout, [](const GmuBlock&) { return true; }));
  CHECK(image.parse_raw(ConstByteView(raw.data(), 7)) == GmuImageStatus::NotWords);
  CHECK(image.parse_raw(ConstByteView()) == GmuImageStatus::Empty);
}

void test_layout() {
  const GmuLayout a630 = gmu_layout(chip(0x06030001));
  CHECK(a630.itcm.address == 0 && a630.itcm.bytes == 0x4000 && a630.dtcm.address == 0x40000 && a630.window_count == 5);
  CHECK(a630.windows[1].address == 0x4000 && a630.windows[3].address == 0x44000 && a630.windows[4].address == 0x60000000);
  const GmuLayout a740 = gmu_layout(chip(0x43050a01));
  CHECK(a740.dtcm.address == 0x10004000 && a740.window_count == 5 && a740.windows[1].bytes == 16 * 1024 * 1024 - 16 * 1024);
  CHECK(a740.windows[4].address == 0xc0000000u && a740.windows[4].bytes == 512u * 1024 * 1024);
  const GmuLayout a650 = gmu_layout(chip(0x06050002));
  CHECK(a650.window_count == 4 && a650.dtcm.address == 0x10004000);
  GmuLayout full = a650;
  for (uint32_t i = 0; i < GmuLayout::kMaxBuffers; ++i) CHECK(full.add_buffer(0x60000000 + i * 0x1000, 0x1000));
  CHECK(!full.add_buffer(0x70000000, 0x1000));
  GmuLayout edge = a650;
  CHECK(!edge.add_buffer(0xfffff000u, 0x2000) && !edge.add_buffer(0x1000, 0) && edge.add_buffer(0xfffff000u, 0x1000));
  CHECK(GmuAddressRange{0x1000, 0x1000}.contains(0x1000, 0x1000) && !GmuAddressRange{0x1000, 0x1000}.contains(0x1004, 0x1000) &&
        !GmuAddressRange{0x1000, 0x1000}.contains(0xfff, 4) && GmuAddressRange{0x1000, 0x1000}.contains(0x2000, 0));
}

// An A750-style block image: versions, a prealloc in the cache window, one in the DTCM (needs nothing), code in the ITCM, data in the DTCM,
// and a block in the cache window that needs the requested memory.
Bytes a7xx_image() {
  Bytes out;
  block(out, 0, 0, AdrenoGmuImage::kCoreVersion, 0x30020001);
  block(out, 0, 0, AdrenoGmuImage::kHfiVersion, 0x20000000);
  block(out, 0x00010000, 0, AdrenoGmuImage::kPrealloc, 0x8000);
  block(out, 0x10004100, 0, AdrenoGmuImage::kPreallocPersist, 0x100);
  block(out, 0x00010000, 0, AdrenoGmuImage::kPrealloc, 0x1000);   // inside the first request: no new request
  block(out, 0x00000000, 0x40, 0, 0);
  block(out, 0x10004000, 0x20, 0, 0);
  block(out, 0x00010100, 0x13, 0, 0);
  block(out, 0, 0, 99, 0);   // a type no source names: ignored
  return out;
}

void test_block_images() {
  const ChipInfo& a750 = chip(0x43051401);
  GmuLayout layout = gmu_layout(a750);
  const Bytes file = a7xx_image();
  AdrenoGmuImage image;
  // The cache block is unplaced until its memory is provided.
  CHECK(image.parse_blocks(view(file), layout) == GmuImageStatus::Unplaced);
  CHECK(image.requests().size() == 1 && image.requests()[0].address == 0x10000 && image.requests()[0].bytes == 0x8000);
  CHECK(image.versions().value[GmuVersions::kCore] == 0x30020001 && image.versions().value[GmuVersions::kHfi] == 0x20000000);
  CHECK(image.versions().present == ((1u << GmuVersions::kCore) | (1u << GmuVersions::kHfi)));
  CHECK(GmuVersions::major(0x30020001) == 3 && GmuVersions::minor(0x30020001) == 2 && GmuVersions::step(0x30020001) == 1);
  CHECK(!image.for_each_block(layout, [](const GmuBlock&) { return true; }));
  CHECK(layout.add_buffer(0x10000, 0x8000));
  CHECK(image.revalidate(layout) == GmuImageStatus::Ok && image.loadable_blocks() == 3);
  struct Seen {
    GmuBlock::Target target;
    uint32_t offset, bytes, buffer;
    uint8_t first;
  };
  std::vector<Seen> seen;
  CHECK(image.for_each_block(layout, [&](const GmuBlock& b) {
    seen.push_back({b.target, b.offset, b.bytes, b.buffer, b.payload[0]});
    return true;
  }));
  CHECK(seen.size() == 3);
  if (seen.size() == 3) {
    CHECK(seen[0].target == GmuBlock::Target::Itcm && seen[0].offset == 0 && seen[0].bytes == 0x40 && seen[0].first == 0x11);
    CHECK(seen[1].target == GmuBlock::Target::Dtcm && seen[1].offset == 0 && seen[1].bytes == 0x20);
    CHECK(seen[2].target == GmuBlock::Target::Buffer && seen[2].buffer == 0 && seen[2].offset == 0x100 && seen[2].bytes == 0x13);
  }
  // A visitor that stops: for_each_block stops and says so.
  uint32_t calls = 0;
  CHECK(!image.for_each_block(layout, [&](const GmuBlock&) { return ++calls < 2; }));
  CHECK(calls == 2);
  // Parsing again with the buffer in place: no request, Ok at once.
  CHECK(image.parse_blocks(view(file), layout) == GmuImageStatus::Ok && image.requests().empty());
}

void test_block_image_errors() {
  const ChipInfo& a740 = chip(0x43050a01);
  const GmuLayout layout = gmu_layout(a740);
  AdrenoGmuImage image;
  {
    Bytes out;   // a request outside every window
    block(out, 0x20000000, 0, AdrenoGmuImage::kPrealloc, 0x1000);
    block(out, 0, 4, 0, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::RequestOutside);
  }
  {
    Bytes out;   // a request that runs past the end of its window
    block(out, 0x10007ff0, 0, AdrenoGmuImage::kPrealloc, 0x20);
    block(out, 0, 4, 0, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::RequestOutside);
  }
  {
    Bytes out;   // a zero-sized request
    block(out, 0x10000, 0, AdrenoGmuImage::kPrealloc, 0);
    block(out, 0, 4, 0, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::RequestOutside);
  }
  {
    Bytes out;   // more requests than the unit keeps
    for (uint32_t i = 0; i <= AdrenoGmuImage::kMaxRequests; ++i) block(out, 0x10000 + i * 0x10000, 0, AdrenoGmuImage::kPrealloc, 0x1000);
    block(out, 0, 4, 0, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::TooManyRequests);
  }
  {
    Bytes out;   // a TCM block of a size that is not whole dwords
    block(out, 0, 6, 0, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::NotWords);
  }
  {
    Bytes out;   // a block that straddles the end of the ITCM
    block(out, 0x3ffc, 8, 0, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::Unplaced);
  }
  {
    Bytes out;   // only metadata: nothing to load
    block(out, 0, 0, AdrenoGmuImage::kCoreVersion, 1);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::Empty);
  }
  {
    Bytes out;   // a header whose size runs past the end
    block(out, 0, 4, 0, 0);
    put32(out, 0);
    put32(out, 0x100);
    put32(out, 0);
    put32(out, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::Truncated);
    out.resize(out.size() - 2);   // a header cut short
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::Truncated);
  }
  {
    Bytes out;   // a size of 0xffffffff: no overflow
    put32(out, 0);
    put32(out, 0xffffffffu);
    put32(out, 0);
    put32(out, 0);
    CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::Truncated);
  }
  CHECK(image.parse_blocks(ConstByteView(), layout) == GmuImageStatus::Empty);
}

void test_capabilities() {
  const ChipInfo& a830 = chip(0x44050001);
  const GmuLayout layout = gmu_layout(a830);
  Bytes out;
  block(out, 0x10004000, 4, AdrenoGmuImage::kCommonCaps, 0, 0x01);   // bytes 01 02 03 04
  block(out, 0x10004004, 4, AdrenoGmuImage::kPlatformCaps, 0, 0x80);
  block(out, 0x10004008, 4, AdrenoGmuImage::kCommonCaps, 0, 0xff);   // a second COMMON_CAPS: the first counts
  block(out, 0, 8, 0, 0);
  AdrenoGmuImage image;
  CHECK(image.parse_blocks(view(out), layout) == GmuImageStatus::Ok);
  CHECK(image.common_capabilities().size() == 4 && image.common_capabilities()[0] == 0x01);
  CHECK(gmu_capability(image.common_capabilities(), kCapabilityVersionInfo));
  CHECK(!gmu_capability(image.common_capabilities(), 1) && gmu_capability(image.common_capabilities(), 9) && !gmu_capability(image.common_capabilities(), 8));
  CHECK(gmu_capability(image.platform_capabilities(), 7) && !gmu_capability(image.platform_capabilities(), 0));
  CHECK(!gmu_capability(image.common_capabilities(), 32) && !gmu_capability(ConstByteView(), 0));
}

void test_handshake() {
  GmuBootHandshake h = gmu_boot_handshake(chip(0x06030001), 0x20010004);
  CHECK(h.mask == 0xffffffffu && h.value == 0xbabefaceu);
  h = gmu_boot_handshake(chip(0x06050002), 0x20010005);
  CHECK(h.mask == 0x1ff && h.value == 0x100);
  h = gmu_boot_handshake(chip(0x44050001), 0);
  CHECK(h.mask == 0x1ff && h.value == 0x100);
}

// Every prefix and every single-bit flip of a block image: no out-of-bounds access (ASan), a verdict for each, and Ok only where it is right.
void test_truncation_and_bit_flips() {
  const ChipInfo& a750 = chip(0x43051401);
  GmuLayout layout = gmu_layout(a750);
  CHECK(layout.add_buffer(0x10000, 0x8000));
  const Bytes file = a7xx_image();
  std::vector<uint64_t> boundaries;
  {
    uint64_t at = 0;
    while (at < file.size()) {
      const uint32_t bytes = file[at + 4] | (file[at + 5] << 8) | (file[at + 6] << 16) | (uint32_t{file[at + 7]} << 24);
      at += 16 + bytes;
      boundaries.push_back(at);
    }
  }
  AdrenoGmuImage image;
  for (uint64_t n = 0; n < file.size(); ++n) {
    Bytes prefix(file.begin(), file.begin() + static_cast<long>(n));   // a copy, so ASan sees the end
    const GmuImageStatus status = image.parse_blocks(view(prefix), layout);
    bool boundary = false;
    for (uint64_t b : boundaries) boundary |= b == n;
    if (!boundary) CHECK(status == GmuImageStatus::Truncated || (n == 0 && status == GmuImageStatus::Empty));
    if (status == GmuImageStatus::Ok) {
      uint64_t total = 0;
      CHECK(image.for_each_block(layout, [&](const GmuBlock& b) {
        total += b.payload.size();
        return true;
      }));
      CHECK(total <= n);
    }
  }
  uint32_t ok = 0, rejected = 0;
  for (uint64_t bit = 0; bit < file.size() * 8; ++bit) {
    Bytes flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const GmuImageStatus status = image.parse_blocks(view(flipped), layout);
    if (status == GmuImageStatus::Ok) {
      ++ok;
      CHECK(image.for_each_block(layout, [&](const GmuBlock& b) {
        // A placed block lies wholly inside its target.
        const GmuAddressRange target = b.target == GmuBlock::Target::Itcm ? layout.itcm
                                       : b.target == GmuBlock::Target::Dtcm ? layout.dtcm
                                                                            : layout.buffers[b.buffer];
        return target.contains(b.address, b.bytes) && b.offset == b.address - target.address && b.payload.size() == b.bytes;
      }));
    } else {
      ++rejected;
    }
  }
  CHECK(ok > 0 && rejected > 0);
}

}  // namespace

int main() {
  test_lookup();
  test_sqe();
  test_raw_images();
  test_layout();
  test_block_images();
  test_block_image_errors();
  test_capabilities();
  test_handshake();
  test_truncation_and_bit_flips();
  if (g_failed) {
    printf("AdrenoGmuFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuFirmwareTest: all passed\n");
  return 0;
}
