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

// The RLC save/restore and clear-state buffers of the IGPs (docs/Hardware/AMD/EvergreenNorthernIslands.md 8.3): layouts word by word,
// odd and even lists, short buffers, addresses that cross 4 GiB, and allocation failure at every step.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRlc.hpp"

using namespace hardware::amd_evergreen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

uint32_t le(ConstByteView v, uint64_t i) {
  return uint32_t{v[i * 4]} | (uint32_t{v[i * 4 + 1]} << 8) | (uint32_t{v[i * 4 + 2]} << 16) | (uint32_t{v[i * 4 + 3]} << 24);
}

void lists() {
  CHECK(rlc_save_restore_list(chip(0x9802)).size() == 81);
  CHECK(rlc_save_restore_list(chip(0x9642)).size() == 81);
  CHECK(rlc_save_restore_list(chip(0x9900)).size() == 122);
  CHECK(rlc_save_restore_list(chip(0x6718)).empty());
  CHECK(rlc_clear_state_extents(chip(0x9640)).data() == tables::kEvergreenCsData);
  CHECK(rlc_clear_state_extents(chip(0x9900)).data() == tables::kCaymanCsData);
  CHECK(rlc_clear_state_extents(chip(0x6898)).empty());
}

void save_restore() {
  const uint32_t odd[] = {0x98F4, 0x9834, 0x9838};
  CHECK(save_restore_buffer_bytes(ArrayView<const uint32_t>(odd)) == (3 * 2 + 1) * 4);
  std::vector<uint8_t> buffer(7 * 4, 0xEE);
  CHECK(build_save_restore_buffer(ArrayView<const uint32_t>(odd), ByteView(buffer.data(), buffer.size())));
  const ConstByteView v(buffer.data(), buffer.size());
  CHECK(le(v, 0) == ((0x9834u >> 2) << 16 | (0x98F4u >> 2)));
  CHECK(le(v, 1) == 0xEEEEEEEE && le(v, 2) == 0xEEEEEEEE);   // the RLC's save slots are not written
  CHECK(le(v, 3) == (0x9838u >> 2));                         // odd count: upper half 0
  CHECK(le(v, 6) == 0);                                      // end marker
  // Too short by one dword; empty list.
  CHECK(!build_save_restore_buffer(ArrayView<const uint32_t>(odd), ByteView(buffer.data(), buffer.size() - 4)));
  CHECK(!build_save_restore_buffer(ArrayView<const uint32_t>(), ByteView(buffer.data(), buffer.size())));
  // The real lists: the kernel's n * 4 rounded to a page is enough (8.3).
  for (const uint16_t d : {0x9802, 0x9900}) {
    const auto list = rlc_save_restore_list(chip(d));
    CHECK(save_restore_buffer_bytes(list) <= ((list.size() * 4 + 4095) & ~uint64_t{4095}));
    std::vector<uint8_t> real(save_restore_buffer_bytes(list), 0);
    CHECK(build_save_restore_buffer(list, ByteView(real.data(), real.size())));
    const ConstByteView rv(real.data(), real.size());
    CHECK(le(rv, 0) == (((list[1] >> 2) << 16) | (list[0] >> 2)));
    CHECK(le(rv, 3 * ((list.size() + 1) / 2)) == 0);
  }
}

void clear_state() {
  const uint32_t a[] = {1, 2, 3};
  const uint32_t b[] = {0xAABBCCDD};
  const tables::ClearExtent extents[] = {
      {tables::ClearSection::Context, 0x28000, 3, a},
      {tables::ClearSection::Clear, 0x3FF00, 1, b},
  };
  const ArrayView<const tables::ClearExtent> e(extents);
  CHECK(clear_state_buffer_bytes(e) == (3 * 2 + 2 + 4) * 4);
  std::vector<uint8_t> buffer(clear_state_buffer_bytes(e), 0);
  const uint64_t gpu = 0x0000000123450000ull;
  CHECK(build_clear_state_buffer(e, gpu, ByteView(buffer.data(), buffer.size())));
  const ConstByteView v(buffer.data(), buffer.size());
  const uint64_t data = gpu + 8 * 4;
  CHECK(le(v, 0) == 0x1);   // upper half of the data area's address
  CHECK(le(v, 1) == static_cast<uint32_t>(data) && le(v, 2) == 0x28000 && le(v, 3) == (0x08000000u | 12));
  CHECK(le(v, 4) == static_cast<uint32_t>(data + 12) && le(v, 5) == 0x3FF00 && le(v, 6) == (0x08000000u | 4));
  CHECK(le(v, 7) == 1);   // end marker
  CHECK(le(v, 8) == 1 && le(v, 9) == 2 && le(v, 10) == 3 && le(v, 11) == 0xAABBCCDD);
  // Short buffer, an extent without values, an address range crossing 4 GiB, a wrapping address.
  CHECK(!build_clear_state_buffer(e, gpu, ByteView(buffer.data(), buffer.size() - 1)));
  const tables::ClearExtent hollow[] = {{tables::ClearSection::Context, 0x28000, 3, nullptr}};
  CHECK(!build_clear_state_buffer(ArrayView<const tables::ClearExtent>(hollow), gpu, ByteView(buffer.data(), buffer.size())));
  CHECK(!build_clear_state_buffer(e, 0xFFFFFFD8ull, ByteView(buffer.data(), buffer.size())));
  CHECK(!build_clear_state_buffer(e, UINT64_MAX - 8, ByteView(buffer.data(), buffer.size())));
  CHECK(!build_clear_state_buffer(ArrayView<const tables::ClearExtent>(), gpu, ByteView(buffer.data(), buffer.size())));
  // The real sections: 9 extents each; Evergreen's first is 488 context registers from 0x28000.
  for (const uint16_t d : {0x9640, 0x9900}) {
    const auto ext = rlc_clear_state_extents(chip(d));
    CHECK(ext.size() == 9);
    std::vector<uint8_t> real(clear_state_buffer_bytes(ext), 0);
    CHECK(build_clear_state_buffer(ext, 0x10000000, ByteView(real.data(), real.size())));
    const ConstByteView rv(real.data(), real.size());
    CHECK(le(rv, 2) == 0x28000 && le(rv, 3) == (0x08000000u | (488 * 4)));
    CHECK(le(rv, 1 + 3 * 9) == 1);
    CHECK(le(rv, 1) == 0x10000000u + (3 * 9 + 2) * 4);
  }
}

uint64_t identity(const void*, const hardware::driver::DmaBuffer& b) { return b.bus(); }

void buffers() {
  drivertest::DmaArena arena(16ull << 20);
  AmdEvergreenRlcBuffers rlc;
  CHECK(!rlc.create(chip(0x6718), arena, identity, nullptr));   // discrete: none
  CHECK(rlc.create(chip(0x9900), arena, identity, nullptr));
  CHECK(rlc.valid());
  CHECK(rlc.addresses().save_restore == hardware::driver::dma_bus_address(rlc.save_restore().data()));
  CHECK((rlc.addresses().save_restore & 0xFF) == 0 && (rlc.addresses().clear_state & 0xFF) == 0);
  CHECK(le(rlc.clear_state(), 1 + 3 * 9) == 1);
  // Allocation failure at each of the two allocations: nothing kept.
  for (uint32_t n = 0; n < 2; ++n) {
    arena.fail_after(n);
    AmdEvergreenRlcBuffers failing;
    CHECK(!failing.create(chip(0x9640), arena, identity, nullptr));
    CHECK(!failing.valid() && failing.addresses().save_restore == 0);
    arena.clear_failures();
  }
  rlc.release();
  CHECK(!rlc.valid());
}

}  // namespace

int main() {
  lists();
  save_restore();
  clear_state();
  buffers();
  if (g_failed) {
    printf("AmdEvergreenRlcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenRlcTest: all passed\n");
  return 0;
}
