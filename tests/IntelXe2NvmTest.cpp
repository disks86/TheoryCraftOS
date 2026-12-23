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

// The on-card flash (Xe2Xe3.md 15.8) against tests/FakeIntelXe2Nvm.hpp: the probe (signature, flash map, region table with every bit
// of the access map and every region word), reads and writes at every offset and length near the alignment edges (no unaligned 64-bit
// access ever), read-modify-write of heads and tails, permissions and the override, every failed access, erase with posted and
// non-posted completion and its time-outs, the options of each platform, bit flips of the descriptor, and two threads sharing the flash.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Nvm.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Nvm.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Nvm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

// Read bits: 0 -> 8, 2 -> 10, 5 -> 13, 11 -> 19, 12 -> 0. Write bits: 0 -> 20, 5 -> 25, 11 -> 31, 12 -> 4. Region 2 is read-only,
// region 9 neither readable nor writable.
constexpr uint32_t kMap = (1u << 8) | (1u << 10) | (1u << 13) | (1u << 19) | (1u << 0) | (1u << 20) | (1u << 25) | (1u << 31) | (1u << 4);

void layout(FakeIntelXe2Nvm& nvm) {
  nvm.set_layout({{0, {0, 1}}, {2, {2, 5}}, {5, {6, 7}}, {9, {8, 9}}, {11, {10, 12}}, {12, {13, 15}}, {3, {4, 4}}, {4, {9, 3}}}, kMap);
  // Recognisable contents outside the descriptor.
  for (uint32_t a = 0x2000; a < 0x10000; ++a) nvm.byte(a) = static_cast<uint8_t>(a * 7 + (a >> 8));
}

struct Rig {
  FakeIntelXe2Nvm fake;
  FakeDriverTime time;
  IntelXe2Mmio mmio{fake, false};
  IntelXe2Nvm nvm{mmio, time};
  Rig() { layout(fake); }
};

void test_probe() {
  CHECK(nvm_map_readable(kMap, 0) && nvm_map_readable(kMap, 12) && !nvm_map_readable(kMap, 9) && !nvm_map_readable(kMap, 16));
  CHECK(nvm_map_writable(kMap, 11) && nvm_map_writable(kMap, 12) && !nvm_map_writable(kMap, 2) && !nvm_map_writable(kMap, 99));
  // Every bit of the access map means exactly one permission.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    uint32_t perms = 0;
    for (uint32_t n = 0; n < 16; ++n) perms += nvm_map_readable(1u << bit, n) + nvm_map_writable(1u << bit, n);
    CHECK(perms == 1);
  }
  const NvmRegion r = nvm_decode_region(0x00120010);
  CHECK(r.present && r.base == 0x10000 && r.limit == 0x12FFF && r.size() == 0x3000);
  CHECK(!nvm_decode_region(0x00050005).present && !nvm_decode_region(0x00030009).present && !nvm_decode_region(0).present);
  CHECK(nvm_decode_region(0x00030009).size() == 0);

  Rig rig;
  CHECK(rig.nvm.read(11, 0, ByteView()) == NvmStatus::NotProbed);
  CHECK(rig.nvm.probe(NvmOptions{}) == NvmStatus::Ok && rig.nvm.probed());
  const NvmRegion d = rig.nvm.region(0), gsc = rig.nvm.region(2), sys = rig.nvm.region(5), pad = rig.nvm.region(9),
                  rom = rig.nvm.region(11), dam = rig.nvm.region(12);
  CHECK(d.present && d.base == 0 && d.limit == 0x1FFF && d.readable && d.writable);
  CHECK(gsc.present && gsc.base == 0x2000 && gsc.limit == 0x5FFF && gsc.readable && !gsc.writable);
  CHECK(sys.present && sys.readable && sys.writable && pad.present && !pad.readable && !pad.writable);
  CHECK(rom.present && rom.base == 0xA000 && rom.limit == 0xCFFF && rom.readable && rom.writable);
  CHECK(dam.present && dam.readable && dam.writable);
  CHECK(!rig.nvm.region(1).present && !rig.nvm.region(3).present && !rig.nvm.region(4).present && !rig.nvm.region(16).present);
  CHECK(exposed_nvm_regions().size() == 6);
  for (const NvmRegionId id : exposed_nvm_regions()) CHECK(nvm_region_name(id)[0] != '?');

  {
    Rig bad;
    bad.fake.put32(0x10, 0x0FF0A55B);
    CHECK(bad.nvm.probe(NvmOptions{}) == NvmStatus::NoSignature && !bad.nvm.probed());
  }
  {
    Rig dead;
    dead.fake.dead = true;
    CHECK(dead.nvm.probe(NvmOptions{}) == NvmStatus::Dead);
  }
  for (uint32_t n = 1; n <= 18; ++n) {
    // A failure on any read of the map or the table ends the probe and is cleared.
    Rig failing;
    failing.fake.fail_access_number = n;
    CHECK(failing.nvm.probe(NvmOptions{}) == NvmStatus::AccessError && !failing.nvm.probed());
    CHECK(failing.fake.access_error() == 0 && failing.nvm.last_access_error() == 1);
  }
  {
    // Every bit flip of the map words and the region table probes without reading outside the flash, and gives consistent regions.
    for (uint32_t word = 0; word < 17; ++word) {
      const uint32_t at = word == 16 ? 0x10C : 0x40 + 4 * word;
      for (uint32_t bit = 0; bit < 32; ++bit) {
        Rig flip;
        flip.fake.put32(at, flip.fake.get32(at) ^ (1u << bit));
        CHECK(flip.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
        for (uint32_t n = 0; n < 16; ++n) {
          const NvmRegion region = flip.nvm.region(n);
          CHECK(!region.present || region.base < region.limit);
          CHECK(region.present || (!region.readable && !region.writable));
        }
      }
    }
    // FLMAP1 pointing the master section anywhere in the first 4 KiB stays inside region 0.
    for (uint32_t base = 0; base < 256; ++base) {
      Rig flmap;
      flmap.fake.put32(0x18, base);
      CHECK(flmap.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
    }
  }
}

void test_read() {
  Rig rig;
  CHECK(rig.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
  const uint32_t base = 0xA000;   // region 11
  for (uint32_t offset = 0; offset < 24; ++offset) {
    for (uint32_t length = 0; length < 40; ++length) {
      Bytes out(length, 0xEE);
      CHECK(rig.nvm.read(11, offset, ByteView(out.data(), out.size())) == NvmStatus::Ok);
      bool same = true;
      for (uint32_t i = 0; i < length; ++i) same &= out[i] == rig.fake.byte(base + offset + i);
      CHECK(same);
    }
  }
  CHECK(rig.fake.stats().unaligned64 == 0 && rig.fake.stats().errors == 0);
  // A whole region: 64-bit accesses do the bulk.
  {
    Bytes all(0x3000);
    const auto before = rig.fake.stats();
    CHECK(rig.nvm.read(11, 0, ByteView(all.data(), all.size())) == NvmStatus::Ok);
    const auto after = rig.fake.stats();
    CHECK(after.reads64 - before.reads64 == 0x3000 / 8 && after.reads32 == before.reads32);
    bool same = true;
    for (uint32_t i = 0; i < all.size(); ++i) same &= all[i] == rig.fake.byte(base + i);
    CHECK(same);
  }
  // Across 1 KiB boundaries from unaligned starts: still no unaligned 64-bit access.
  for (const uint32_t offset : {0x3FDu, 0x3FEu, 0x3FFu, 0x7FBu, 0x401u}) {
    Bytes out(64);
    CHECK(rig.nvm.read(11, offset, ByteView(out.data(), out.size())) == NvmStatus::Ok);
    CHECK(out[0] == rig.fake.byte(base + offset) && out[63] == rig.fake.byte(base + offset + 63));
  }
  CHECK(rig.fake.stats().unaligned64 == 0);
  // The last bytes of a region and one past.
  Bytes four(4);
  CHECK(rig.nvm.read(11, 0x3000 - 4, ByteView(four.data(), 4)) == NvmStatus::Ok);
  CHECK(rig.nvm.read(11, 0x3000 - 3, ByteView(four.data(), 4)) == NvmStatus::OutOfRange);
  CHECK(rig.nvm.read(11, 0x3001, ByteView()) == NvmStatus::OutOfRange);
  CHECK(rig.nvm.read(11, ~uint64_t{0} - 1, ByteView(four.data(), 4)) == NvmStatus::OutOfRange);
  CHECK(rig.nvm.read(1, 0, ByteView(four.data(), 4)) == NvmStatus::NoRegion);
  CHECK(rig.nvm.read(40, 0, ByteView(four.data(), 4)) == NvmStatus::NoRegion);
  CHECK(rig.nvm.read(9, 0, ByteView(four.data(), 4)) == NvmStatus::NoReadAccess);
  CHECK(rig.nvm.read(2, 0, ByteView(four.data(), 4)) == NvmStatus::Ok);   // read-only is readable
  // A failed access mid-read: reported and cleared.
  Bytes big(64);
  Rig failing;
  CHECK(failing.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
  failing.fake.fail_access_number = 18 + 3;   // the third trigger access of the read
  CHECK(failing.nvm.read(11, 0, ByteView(big.data(), big.size())) == NvmStatus::AccessError);
  CHECK(failing.fake.access_error() == 0 && failing.nvm.last_address_error() == 16);
  CHECK(nvm_status_name(NvmStatus::EraseTimeout)[0] != '?');
}

void test_write() {
  Rig rig;
  CHECK(rig.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
  const uint32_t base = 0x6000;   // region 5
  uint32_t pattern = 1;
  for (uint32_t offset = 0; offset < 20; ++offset) {
    for (uint32_t length = 0; length < 36; ++length) {
      const Bytes before(rig.fake.flash().begin() + base, rig.fake.flash().begin() + base + 0x2000);
      Bytes data(length);
      for (uint8_t& b : data) b = static_cast<uint8_t>(pattern++ * 37);
      CHECK(rig.nvm.write(5, offset, ConstByteView(data.data(), data.size())) == NvmStatus::Ok);
      bool good = true;
      for (uint32_t i = 0; i < 0x2000; ++i) {
        const bool inside = i >= offset && i < offset + length;
        good &= rig.fake.byte(base + i) == (inside ? data[i - offset] : before[i]);
      }
      CHECK(good);
    }
  }
  CHECK(rig.fake.stats().unaligned64 == 0 && rig.fake.stats().errors == 0);
  // Read-only region: refused before any access; with the override it is written.
  Bytes data = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  const uint32_t writes = rig.fake.stats().writes32 + rig.fake.stats().writes64;
  CHECK(rig.nvm.write(2, 3, ConstByteView(data.data(), data.size())) == NvmStatus::NoWriteAccess);
  CHECK(rig.fake.stats().writes32 + rig.fake.stats().writes64 == writes);
  CHECK(rig.nvm.write(9, 0, ConstByteView(data.data(), data.size())) == NvmStatus::NoWriteAccess);
  CHECK(rig.nvm.write(5, 0x2000 - 8, ConstByteView(data.data(), data.size())) == NvmStatus::OutOfRange);
  Rig over;
  NvmOptions o;
  o.write_override = true;
  over.fake.override_on = true;
  CHECK(over.nvm.probe(o) == NvmStatus::Ok);
  CHECK(over.nvm.write(2, 3, ConstByteView(data.data(), data.size())) == NvmStatus::Ok);
  CHECK(over.fake.byte(0x2003) == 1 && over.fake.byte(0x200B) == 9);
  // The override option without the hardware's override: the hardware refuses, reported as an access error.
  Rig refused;
  CHECK(refused.nvm.probe(o) == NvmStatus::Ok);
  CHECK(refused.nvm.write(2, 0, ConstByteView(data.data(), 4)) == NvmStatus::AccessError && refused.fake.access_error() == 0);
}

void test_erase() {
  {
    Rig rig;
    CHECK(rig.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
    const uint64_t t0 = rig.time.now_us();
    CHECK(rig.nvm.erase(11, 0x1000, 0x2000) == NvmStatus::Ok);
    CHECK(rig.time.now_us() - t0 == 50'000);   // one gap between the two erases
    bool erased = true;
    for (uint32_t a = 0xB000; a < 0xD000; ++a) erased &= rig.fake.byte(a) == 0xFF;
    CHECK(erased && rig.fake.byte(0xAFFF) != 0xFF && rig.fake.stats().erases == 2);
    CHECK(rig.nvm.erase(11, 0x800, 0x1000) == NvmStatus::Unaligned && rig.nvm.erase(11, 0, 0x800) == NvmStatus::Unaligned);
    CHECK(rig.nvm.erase(11, 0x2000, 0x2000) == NvmStatus::OutOfRange);
    CHECK(rig.nvm.erase(2, 0, 0x1000) == NvmStatus::NoWriteAccess);
    CHECK(rig.nvm.erase(11, 0, 0) == NvmStatus::Ok);
  }
  {
    // Non-posted: the debug bit is polled every 10 ms and cleared (only bit 23).
    Rig rig;
    rig.fake.non_posted = true;
    rig.fake.erase_busy_reads = 3;
    NvmOptions o;
    o.erase_non_posted = true;
    CHECK(rig.nvm.probe(o) == NvmStatus::Ok);
    const uint64_t t0 = rig.time.now_us();
    CHECK(rig.nvm.erase(12, 0, 0x1000) == NvmStatus::Ok);
    CHECK(rig.time.now_us() - t0 == 3 * 10'000);
    CHECK(rig.fake.debug_writes().size() == 1 && rig.fake.debug_writes()[0] == (1u << 23) && rig.fake.debug() == 0);
    // Never done: 3000 polls.
    rig.fake.erase_busy_reads = FakeIntelXe2Nvm::kNever;
    const uint64_t t1 = rig.time.now_us();
    CHECK(rig.nvm.erase(12, 0x1000, 0x1000) == NvmStatus::EraseTimeout);
    CHECK(rig.time.now_us() - t1 == 3000ull * 10'000);
  }
  {
    // A refused erase is an access error.
    Rig rig;
    NvmOptions o;
    o.write_override = true;
    CHECK(rig.nvm.probe(o) == NvmStatus::Ok);
    CHECK(rig.nvm.erase(2, 0, 0x1000) == NvmStatus::AccessError && rig.fake.access_error() == 0);
  }
}

void test_options() {
  Xe2Identity bmg;
  bmg.platform = Xe2Platform::Battlemage;
  bmg.graphics = graphics_ip(2001);
  bmg.media = media_ip(1301);
  Xe2Identity cri;
  cri.platform = Xe2Platform::CrescentIsland;
  cri.graphics = graphics_ip(3511);
  cri.media = media_ip(3503);
  Xe2Identity lnl;
  lnl.platform = Xe2Platform::LunarLake;
  lnl.graphics = graphics_ip(2004);
  lnl.media = media_ip(2000);
  FakeIntelXe2Nvm fake;
  IntelXe2Mmio mmio(fake, false);
  NvmOptions o;
  CHECK(!nvm_options(lnl, mmio, true, &o));
  fake.fwsts2_value = 0x8;
  fake.protected_value = 1u << 13;
  CHECK(nvm_options(bmg, mmio, true, &o) && !o.write_override && !o.erase_non_posted);
  fake.fwsts2_value = 0x7;
  fake.protected_value = 0;
  CHECK(nvm_options(bmg, mmio, false, &o) && o.write_override && o.erase_non_posted);
  CHECK(nvm_options(cri, mmio, true, &o) && o.write_override);
  CHECK(nvm_options(cri, mmio, false, &o) && !o.write_override);
}

void test_threads() {
  Rig rig;
  CHECK(rig.nvm.probe(NvmOptions{}) == NvmStatus::Ok);
  std::vector<std::thread> threads;
  std::atomic<int> bad{0};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      Bytes out(37);
      for (int i = 0; i < 200; ++i) {
        const uint32_t offset = static_cast<uint32_t>((t * 101 + i * 13) % 0x2F00);
        if (rig.nvm.read(11, offset, ByteView(out.data(), out.size())) != NvmStatus::Ok) ++bad;
        for (uint32_t k = 0; k < out.size(); ++k) bad += out[k] != rig.fake.byte(0xA000 + offset + k);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(bad == 0 && rig.fake.stats().errors == 0);
}

}  // namespace

int main() {
  test_probe();
  test_read();
  test_write();
  test_erase();
  test_options();
  test_threads();
  if (g_failed) {
    printf("IntelXe2NvmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2NvmTest: all passed\n");
  return 0;
}
