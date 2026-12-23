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

// Host test of the firmware layouts (AmdFwAutoload) against docs/Hardware/AMD/FirmwarePspSmu.md sections 8.6.1 and 8.7: the firmware buffer
// with the MEC jump table, the CP jump-table buffer, and the RLC autoload TOC v1/v2 (units, stop rules, GC 10 page rounding, buffer size,
// copies, the GC 11 and GC 12 patches), with truncation and bit-flip runs over built TOC files.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Utility/ByteStream.hpp"

using namespace hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

void v1_entry(std::vector<uint8_t>& toc, uint32_t id, uint32_t offset_dw, uint32_t size_dw) {
  put32(toc, (id << 25) | offset_dw);
  put32(toc, (size_dw << 14) | 1);   // load_at_boot
  put32(toc, 0x00011234);
  put32(toc, 0x00025678);
}

void v2_entry(std::vector<uint8_t>& toc, uint32_t id, uint32_t offset_32, uint32_t size, bool x16) {
  put32(toc, (id << 25) | offset_32);
  put32(toc, (size << 14) | (x16 ? (1u << 12) : 0) | (1u << 3));
}

void test_buffer_layout() {
  FirmwareBufferLayout l;
  FirmwareBufferLayout::Placement a, code, jt, b;
  CHECK(l.add(100, &a) == LayoutError::None && a.offset == 0 && a.bytes == 100);
  CHECK(l.add_mec(0x2100, 0x800, &code, &jt) == LayoutError::None);
  CHECK(code.offset == 0x1000 && jt.offset == 0x1000 + 0x3000 && jt.bytes == 0x800);
  CHECK(l.add(0x1000, &b) == LayoutError::None && b.offset == 0x5000);
  CHECK(l.total_bytes() == 0x6000 && l.count() == 3);
  CHECK(l.add(0xFFFFF000u, &b) == LayoutError::Overflow);
  FirmwareBufferLayout full;
  for (uint32_t i = 0; i < FirmwareBufferLayout::kMaxImages; ++i) CHECK(full.add(1, &b) == LayoutError::None);
  CHECK(full.add(1, &b) == LayoutError::TooMany);
}

void test_jump_tables() {
  const uint8_t ce[8] = {1, 1, 1, 1, 2, 2, 2, 2}, pfp[4] = {3, 3, 3, 3}, mec[4] = {5, 5, 5, 5};
  const ConstByteView tables[5] = {ConstByteView(ce, 8), ConstByteView(pfp, 4), ConstByteView(), ConstByteView(mec, 4), ConstByteView(mec, 4)};
  CHECK(cp_jump_tables_bytes(tables) == 20);
  std::vector<uint8_t> out(20, 0xEE);
  uint64_t written = 0;
  CHECK(build_cp_jump_tables(tables, ByteView(out.data(), out.size()), &written) == LayoutError::None && written == 20);
  CHECK(out[0] == 1 && out[4] == 2 && out[8] == 3 && out[12] == 5 && out[16] == 5);
  CHECK(build_cp_jump_tables(tables, ByteView(out.data(), 19), &written) == LayoutError::BufferTooSmall);
}

void test_toc_v1_gc10() {
  std::vector<uint8_t> toc;
  v1_entry(toc, 1, 0x10, 0x40);       // RLC_G at 0x40 bytes, 0x100 bytes
  v1_entry(toc, 0x13, 0x1001, 0x20);  // CP_CE at 0x4004 bytes: rounded up to 0x5000
  v1_entry(toc, 0x0F, 0x2000, 0x400);  // SDMA0 at 0x8000, 0x1000 bytes
  v1_entry(toc, 0, 0, 0);             // the end
  v1_entry(toc, 3, 0x9000, 1);        // never read
  AutoloadToc t;
  CHECK(parse_autoload_toc(ConstByteView(toc.data(), toc.size()), AutoloadGc::Gc10, &t) == LayoutError::None);
  CHECK(t.entry_count == 3 && t.id_count == 0x26);
  CHECK(t.entries[1].present && t.entries[1].offset == 0x40 && t.entries[1].bytes == 0x100);
  CHECK(t.entries[0x13].offset == 0x5000 && t.entries[0x13].bytes == 0x80);
  CHECK(t.entries[0x0F].offset == 0x8000 && t.entries[0x0F].bytes == 0x1000);
  CHECK(!t.entries[3].present);
  CHECK(t.last_id == 0x0F);
  CHECK(t.buffer_alignment() == 4096);
  CHECK(t.buffer_bytes(0x100) == 0x9000);
  CHECK(t.buffer_bytes(0xA001) == 0xB000);
  // Copies.
  std::vector<uint8_t> buffer(t.buffer_bytes(0), 0);
  const uint8_t image[0x80] = {0xAB};
  CHECK(autoload_copy(t, 0x13, ConstByteView(image, 0x80), ByteView(buffer.data(), buffer.size())) == LayoutError::None);
  CHECK(buffer[0x5000] == 0xAB);
  std::vector<uint8_t> big(0x81, 1);
  CHECK(autoload_copy(t, 0x13, ConstByteView(big.data(), big.size()), ByteView(buffer.data(), buffer.size())) == LayoutError::TooLarge);
  CHECK(autoload_copy(t, 3, ConstByteView(image, 4), ByteView(buffer.data(), buffer.size())) == LayoutError::BadId);
  CHECK(autoload_copy(t, 200, ConstByteView(image, 4), ByteView(buffer.data(), buffer.size())) == LayoutError::BadId);
  CHECK(autoload_copy(t, 0x0F, ConstByteView(big.data(), 4), ByteView(buffer.data(), 0x8002)) == LayoutError::BufferTooSmall);
  // GC 10 has no patch.
  std::vector<uint8_t> copy(toc);
  CHECK(autoload_patch_toc(AutoloadGc::Gc10, ByteView(copy.data(), copy.size()), 0x6) == LayoutError::None && copy == toc);
}

void test_toc_v1_gc11() {
  std::vector<uint8_t> toc;
  v1_entry(toc, 0x0D, 0x1001, 0x20);   // CP_PFP: no rounding on GC 11
  v1_entry(toc, 0x25, 0x10, 0x10);     // id 37 = SOC21 MAX: the walk stops
  v1_entry(toc, 0x05, 0x20, 0x10);
  AutoloadToc t;
  CHECK(parse_autoload_toc(ConstByteView(toc.data(), toc.size()), AutoloadGc::Gc11, &t) == LayoutError::None);
  CHECK(t.entry_count == 1 && t.entries[0x0D].offset == 0x4004 && !t.entries[5].present);
  CHECK(t.buffer_alignment() == 65536 && t.buffer_bytes(0) == 0x10000);
  std::vector<uint8_t> copy(64, 0);
  CHECK(autoload_patch_toc(AutoloadGc::Gc11, ByteView(copy.data(), copy.size()), (1ull << 13) | (1ull << 36)) == LayoutError::None);
  ByteReader r(ConstByteView(copy.data(), copy.size()));
  r.seek(56);
  const uint64_t lo = r.le32(), hi = r.le32();
  CHECK(((hi << 32) | lo) == ((1ull << 13) | (1ull << 36) | 1));
  CHECK(copy[55] == 0);
  CHECK(autoload_patch_toc(AutoloadGc::Gc11, ByteView(copy.data(), 7), 1) == LayoutError::BufferTooSmall);
}

void test_toc_v2_gc12() {
  std::vector<uint8_t> toc;
  v2_entry(toc, 0x01, 0x10, 0x40, false);   // offset 0x200, 0x100 bytes
  v2_entry(toc, 0x14, 0x100, 0x3, true);    // offset 0x2000, 3 x 1024 dwords = 0x3000 bytes
  v2_entry(toc, 0x4C, 0x80000, 0x1, false);  // the last valid id, offset 16 MiB
  v2_entry(toc, 0x4D, 0x1, 1, false);       // MAX: the walk stops (the check the old driver lacks)
  AutoloadToc t;
  CHECK(parse_autoload_toc(ConstByteView(toc.data(), toc.size()), AutoloadGc::Gc12, &t) == LayoutError::None);
  CHECK(t.entry_count == 3);
  CHECK(t.entries[1].offset == 0x200 && t.entries[1].bytes == 0x100);
  CHECK(t.entries[0x14].offset == 0x2000 && t.entries[0x14].bytes == 0x3000);
  CHECK(t.entries[0x4C].offset == 0x1000000 && t.last_id == 0x4C);
  CHECK(t.buffer_bytes(0) == 23ull << 20);
  CHECK(t.buffer_bytes((24ull << 20) + 1) == (24ull << 20) + 0x10000);
  std::vector<uint8_t> copy(32, 0);
  CHECK(autoload_patch_toc(AutoloadGc::Gc12, ByteView(copy.data(), copy.size()), 0) == LayoutError::None);
  CHECK(copy[24] == 1 && copy[27] == 165 && copy[28] == 0 && copy[23] == 0);
}

void test_limits_and_fuzz() {
  // 64 entries at most.
  std::vector<uint8_t> toc;
  for (uint32_t i = 0; i < 70; ++i) v1_entry(toc, 1 + (i % 30), i * 0x10, 1);
  AutoloadToc t;
  CHECK(parse_autoload_toc(ConstByteView(toc.data(), toc.size()), AutoloadGc::Gc11, &t) == LayoutError::None);
  CHECK(t.entry_count == kAutoloadMaxEntries);
  // Truncation: every cut inside an entry is reported; cuts on an entry boundary parse the entries before it.
  std::vector<uint8_t> base;
  v1_entry(base, 1, 0x10, 0x40);
  v1_entry(base, 2, 0x100, 0x40);
  v1_entry(base, 3, 0x200, 0x40);
  for (uint64_t cut = 0; cut < base.size(); ++cut) {
    const LayoutError e = parse_autoload_toc(ConstByteView(base.data(), cut), AutoloadGc::Gc11, &t);
    CHECK(e == (cut % 16 == 0 ? LayoutError::None : LayoutError::Truncated));
  }
  // Bit flips: never out of bounds; whatever parses keeps offset + size inside 32 bits and ids inside the chip's count.
  for (const AutoloadGc gc : {AutoloadGc::Gc10, AutoloadGc::Gc11, AutoloadGc::Gc12}) {
    for (uint64_t bit = 0; bit < base.size() * 8; ++bit) {
      std::vector<uint8_t> f(base);
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      AutoloadToc ft;
      if (parse_autoload_toc(ConstByteView(f.data(), f.size()), gc, &ft) != LayoutError::None) continue;
      for (uint32_t id = 0; id < kAutoloadMaxIds; ++id) {
        if (!ft.entries[id].present) continue;
        CHECK(id < ft.id_count && id != 0);
        CHECK(uint64_t{ft.entries[id].offset} + ft.entries[id].bytes <= 0xFFFFFFFFull);
      }
      std::vector<uint8_t> buffer(0x10000);
      const uint8_t image[16] = {};
      for (uint32_t id = 0; id < kAutoloadMaxIds; ++id) (void)autoload_copy(ft, id, ConstByteView(image, 16), ByteView(buffer.data(), buffer.size()));
    }
  }
}

}  // namespace

int main() {
  test_buffer_layout();
  test_jump_tables();
  test_toc_v1_gc10();
  test_toc_v1_gc11();
  test_toc_v2_gc12();
  test_limits_and_fuzz();
  if (g_failed) {
    printf("AmdFwAutoloadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwAutoloadTest: all passed\n");
  return 0;
}
