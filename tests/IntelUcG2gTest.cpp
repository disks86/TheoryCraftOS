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

// GuC-to-GuC channels (GuCHuC/IntelUcG2g, docs/Hardware/Intel/GuCHuC.md 8.7): the slot arithmetic worked by hand for three GuCs and checked
// for every topology up to eight GuCs (one GuC's "out" slot is the other's "in" slot, every slot used by exactly one channel direction),
// the registration and deregistration messages against the CT GuC model, the shared-buffer placement, the test actions, and the failures.
#include <stdint.h>
#include <stdio.h>
#include <set>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcG2g.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

uint32_t slot_of(UcG2gGt near, UcG2gGt far, uint32_t type, UcG2gTopology t) {
  uint32_t s = 0xFFFF;
  return uc_g2g_slot(near, far, type, t, &s) ? s : 0xFFFF;
}

void test_slots() {
  // Three tiles, one GT each (no folding): channels (0,1), (0,2), (1,2) are indices 0, 1, 2.
  const UcG2gTopology three{3, 3};
  CHECK(slot_of({0, 0}, {1, 0}, 0, three) == 0 && slot_of({0, 0}, {1, 0}, 1, three) == 1);
  CHECK(slot_of({0, 0}, {2, 0}, 0, three) == 2 && slot_of({0, 0}, {2, 0}, 1, three) == 3);
  CHECK(slot_of({1, 0}, {2, 0}, 0, three) == 4 && slot_of({1, 0}, {2, 0}, 1, three) == 5);
  CHECK(slot_of({2, 0}, {1, 0}, 0, three) == 5 && slot_of({2, 0}, {1, 0}, 1, three) == 4);   // the far end: direction swapped
  // Meteor Lake: one tile, two GTs: the device bit is folded in.
  const UcG2gTopology mtl{2, 1};
  CHECK(mtl.fold_dev() && slot_of({0, 0}, {0, 1}, 0, mtl) == 0 && slot_of({0, 0}, {0, 1}, 1, mtl) == 1);
  CHECK(slot_of({0, 1}, {0, 0}, 0, mtl) == 1 && slot_of({0, 1}, {0, 0}, 1, mtl) == 0);
  // No slot: the same GuC, an id outside the topology, a bad type, too many GuCs.
  uint32_t s = 0;
  CHECK(!uc_g2g_slot({0, 0}, {0, 0}, 0, mtl, &s) && !uc_g2g_slot({0, 0}, {1, 0}, 0, mtl, &s) && !uc_g2g_slot({0, 0}, {0, 1}, 2, mtl, &s));
  CHECK(!uc_g2g_slot({0, 0}, {1, 0}, 0, UcG2gTopology{9, 9}, &s) && !uc_g2g_slot({0, 0}, {1, 0}, 0, UcG2gTopology{1, 1}, &s));
  CHECK(uc_g2g_slot_count(1) == 0 && uc_g2g_slot_count(2) == 2 && uc_g2g_slot_count(4) == 12 && uc_g2g_bytes(2) == 4096 + 2 * 4096);
  // Every topology: each slot used by exactly two (near, far, type) triples, which are the two ends of one direction.
  for (uint32_t tiles = 1; tiles <= 8; ++tiles) {
    for (uint32_t per_tile = 1; per_tile <= 2; ++per_tile) {
      const uint32_t n = tiles * per_tile;
      if (n < 2 || n > 8) continue;
      const UcG2gTopology t{n, tiles};
      std::vector<UcG2gGt> gts;
      for (uint32_t tile = 0; tile < tiles; ++tile)
        for (uint32_t dev = 0; dev < per_tile; ++dev) gts.push_back(UcG2gGt{static_cast<uint8_t>(tile), static_cast<uint8_t>(dev)});
      std::vector<int> uses(uc_g2g_slot_count(n), 0);
      for (const UcG2gGt& a : gts) {
        for (const UcG2gGt& b : gts) {
          if (a == b) continue;
          for (uint32_t type = 0; type < 2; ++type) {
            const uint32_t slot = slot_of(a, b, type, t);
            CHECK(slot < uses.size());
            if (slot < uses.size()) ++uses[slot];
            CHECK(slot_of(b, a, 1 - type, t) == slot);   // my "out" is your "in"
          }
        }
      }
      for (int u : uses) CHECK(u == 2);
      CHECK(uc_g2g_slot_count(n) * 64 <= 4096);
    }
  }
  CHECK(uc_g2g_register_param({1, 1}, 1, 4096) == 0x11100 && uc_g2g_register_param({0, 0}, 0, 8192) == 0x1 &&
        uc_g2g_deregister_param({2, 0}, 1) == 0x2100);
}

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  std::vector<Dwords> sent;
  int refuse_at = -1;
  Rig() : guc(time), model(guc, ggtt), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop) {
    p.platform = UcPlatformId::MeteorLake;
    p.graphics_ip = 1270;
    p.media_ip = 1300;
    model.on_message = [this](const Message& m) {
      sent.push_back(m.hxg);
      const bool refuse = static_cast<int>(sent.size()) - 1 == refuse_at;
      return std::vector<Message>{refuse ? FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 0) : FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
};

void test_register() {
  Rig rig;
  const UcG2gTopology mtl{2, 1};
  const UcG2gGt primary{0, 0}, media{0, 1};
  UcG2g g2g(rig.ct, rig.ggtt, kFloor, kTop, primary, mtl);
  const UcG2gGt both[2] = {primary, media};
  CHECK(g2g.register_all(ArrayView<const UcG2gGt>(both, 2)) == UcG2gStatus::NoMemory);
  CHECK(g2g.allocate() == UcG2gStatus::Ok);
  const uint64_t base = g2g.base();
  CHECK(base % 4096 == 0 && base >= kFloor);
  // Descriptors the GuC left behind are zeroed before registering.
  uint8_t* d = rig.ggtt.at(base, 128);
  for (int i = 0; i < 128; ++i) d[i] = 0xEE;
  CHECK(g2g.register_all(ArrayView<const UcG2gGt>(both, 2)) == UcG2gStatus::Ok && g2g.registered() == 2);
  CHECK(rig.sent.size() == 2);
  if (rig.sent.size() == 2) {
    CHECK(rig.sent[0] == Dwords({0x00004507, 0x10000, static_cast<uint32_t>(base), static_cast<uint32_t>(base + 4096)}));
    CHECK(rig.sent[1] == Dwords({0x00004507, 0x10100, static_cast<uint32_t>(base + 64), static_cast<uint32_t>(base + 8192)}));
  }
  bool zero = true;
  for (int i = 0; i < 128; ++i) zero &= d[i] == 0;
  CHECK(zero);
  CHECK(g2g.register_all(ArrayView<const UcG2gGt>(both, 2)) == UcG2gStatus::AlreadyRegistered);
  CHECK(g2g.deregister_all() == UcG2gStatus::Ok && g2g.registered() == 0);
  CHECK(rig.sent.size() == 4 && rig.sent[2] == Dwords({0x00004508, 0x10100}) && rig.sent[3] == Dwords({0x00004508, 0x10000}));
  // The media GuC registers the mirror slots.
  UcG2g other(rig.ct, rig.ggtt, kFloor, kTop, media, mtl);
  CHECK(other.allocate() == UcG2gStatus::Ok);
  CHECK(other.register_all(ArrayView<const UcG2gGt>(both, 2)) == UcG2gStatus::Ok);
  CHECK(rig.sent.back() == Dwords({0x00004507, 0x00100, static_cast<uint32_t>(other.base()), static_cast<uint32_t>(other.base() + 4096)}));
  // Test messages.
  const uint32_t payload[3] = {7, 8, 9};
  CHECK(g2g.test_send(media, ArrayView<const uint32_t>(payload, 3)) == UcCtStatus::Ok && rig.sent.back() == Dwords({0x0000F001, 0, 1, 3, 7, 8, 9}));
  std::vector<uint32_t> big(252, 1);
  CHECK(g2g.test_send(media, ArrayView<const uint32_t>(big.data(), 252)) == UcCtStatus::BadRequest);
  CHECK(g2g.test_send(media, ArrayView<const uint32_t>(big.data(), 251)) == UcCtStatus::Ok);
  const uint32_t recv[6] = {0, 1, 3, 11, 12, 13};
  UcG2gTestMessage m;
  CHECK(uc_g2g_decode_test_recv(ArrayView<const uint32_t>(recv, 6), &m) && m.sender.tile == 0 && m.sender.dev == 1 && m.payload.size() == 3 &&
        m.payload[2] == 13);
  for (uint32_t n = 0; n < 6; ++n) CHECK(!uc_g2g_decode_test_recv(ArrayView<const uint32_t>(recv, n), &m));
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
}

void test_failures() {
  Rig rig;
  const UcG2gTopology three{3, 3};
  const UcG2gGt a{0, 0}, b{1, 0}, c{2, 0};
  {
    UcG2g g(rig.ct, rig.ggtt, kFloor, kTop, a, UcG2gTopology{1, 1});
    CHECK(g.allocate() == UcG2gStatus::BadTopology);
    UcG2g h(rig.ct, rig.ggtt, kFloor, kTop, a, UcG2gTopology{9, 9});
    CHECK(h.allocate() == UcG2gStatus::BadTopology);
  }
  UcG2g g(rig.ct, rig.ggtt, kFloor, kTop, a, three);
  rig.ggtt.fail_after(0);
  CHECK(g.allocate() == UcG2gStatus::OutOfMemory);
  rig.ggtt.fail_after(-1);
  CHECK(g.allocate() == UcG2gStatus::Ok);
  const UcG2gGt dup[3] = {a, b, b};
  CHECK(g.register_all(ArrayView<const UcG2gGt>(dup, 3)) == UcG2gStatus::BadTopology && rig.sent.empty());
  const UcG2gGt outside[2] = {a, UcG2gGt{5, 0}};
  CHECK(g.register_all(ArrayView<const UcG2gGt>(outside, 2)) == UcG2gStatus::BadTopology && rig.sent.empty());
  const UcG2gGt too_many[4] = {a, b, c, c};
  CHECK(g.register_all(ArrayView<const UcG2gGt>(too_many, 4)) == UcG2gStatus::BadTopology);
  // Refused on the third message: two stay registered and are deregistered.
  rig.refuse_at = 2;
  const UcG2gGt all[3] = {a, b, c};
  CHECK(g.register_all(ArrayView<const UcG2gGt>(all, 3)) == UcG2gStatus::Transport && g.registered() == 2);
  CHECK(g.deregister_all() == UcG2gStatus::Ok && rig.sent.size() == 5);
  rig.refuse_at = -1;
  CHECK(g.register_all(ArrayView<const UcG2gGt>(all, 3)) == UcG2gStatus::Ok && g.registered() == 4);
  CHECK(rig.sent.size() == 9);
  // The shared placement.
  std::vector<uint8_t> shared(uc_g2g_bytes(3));
  UcG2g s(rig.ct, rig.ggtt, kFloor, kTop, b, three);
  CHECK(s.use_shared(ByteView(shared.data(), shared.size() - 1), 0x400000) == UcG2gStatus::NoMemory);
  CHECK(s.use_shared(ByteView(shared.data(), shared.size()), 0x400800) == UcG2gStatus::NoMemory);
  CHECK(s.use_shared(ByteView(shared.data(), shared.size()), 0x1000) == UcG2gStatus::NoMemory);
  CHECK(s.use_shared(ByteView(shared.data(), shared.size()), kTop - 4096) == UcG2gStatus::NoMemory);
  CHECK(s.use_shared(ByteView(shared.data(), shared.size()), 0x400000) == UcG2gStatus::Ok && s.base() == 0x400000);
  CHECK(s.descriptor_ggtt(5) == 0x400000 + 5 * 64 && s.ring_ggtt(5) == 0x400000 + 4096 + 5 * 4096);
  const size_t before = rig.sent.size();
  CHECK(s.register_all(ArrayView<const UcG2gGt>(all, 3)) == UcG2gStatus::Ok && rig.sent.size() == before + 4);
  // b to a: channel 0, b is the far end: in = slot 1, out = slot 0; b to c: channel 2: in = 4, out = 5.
  CHECK(rig.sent[before][2] == 0x400000 + 64 && rig.sent[before + 1][2] == 0x400000 && rig.sent[before + 2][2] == 0x400000 + 4 * 64 &&
        rig.sent[before + 3][3] == 0x400000 + 4096 + 5 * 4096);
}

}  // namespace

int main() {
  test_slots();
  test_register();
  test_failures();
  if (g_failed) {
    printf("IntelUcG2gTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcG2gTest: all passed\n");
  return 0;
}
