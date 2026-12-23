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

// Host test of the interrupt routing of the AMD video unit against docs/Hardware/AMD/VideoCodecs.md sections 4.3 and 14: the rows of the
// source table entered by hand, every ring of every version routed back to itself from the entry ring_interrupt() gives for it (and no
// other entry of a sweep over clients, sources 100-200 and ring data routed to a ring that does not raise it), poison and the unused UVD
// trap of the unified-queue generations, entries for a wrong client, instance or ring refused, and the VCE 3 trap acknowledgement.
#include <stdio.h>
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr IpVersion V(uint8_t a, uint8_t b, uint8_t c) { return IpVersion{a, b, c}; }

bool is_fence(const Optional<InterruptRoute>& r, RingKind kind, uint32_t instance, uint32_t ring) {
  return r.has_value() && r->action == InterruptAction::Fence && r->ring_kind == kind && r->instance == instance && r->ring == ring;
}

IhEntry entry(IhClient client, uint32_t source, uint32_t data = 0, uint32_t node = 0) {
  IhEntry e;
  e.client = client;
  e.source = source;
  e.src_data0 = data;
  e.node_instance = node;
  return e;
}

void test_table_rows() {
  // UVD 3.1 to 6.x: legacy 124; UVD 6 encode 119 + i.
  CHECK(is_fence(route_interrupt(EngineKind::Uvd, V(4, 2, 0), entry(IhClient::Legacy, 124)), RingKind::Decode, 0, 0));
  CHECK(is_fence(route_interrupt(EngineKind::Uvd, V(6, 3, 0), entry(IhClient::Legacy, 120)), RingKind::Encode, 0, 1));
  CHECK(!route_interrupt(EngineKind::Uvd, V(5, 0, 0), entry(IhClient::Legacy, 119)).has_value());   // UVD 5 has no encode ring
  // UVD 7: the second instance on UVD1.
  CHECK(is_fence(route_interrupt(EngineKind::Uvd, V(7, 2, 0), entry(IhClient::Uvd1, 119)), RingKind::Encode, 1, 0));
  CHECK(!route_interrupt(EngineKind::Uvd, V(7, 0, 0), entry(IhClient::Legacy, 124)).has_value());
  // VCE: 167 with the ring in src_data[0]; VCE 1/2 have two rings, VCE 3 three; VCE 4 on VCE0.
  CHECK(is_fence(route_interrupt(EngineKind::Vce, V(3, 0, 0), entry(IhClient::Legacy, 167, 2)), RingKind::Encode, 0, 2));
  CHECK(!route_interrupt(EngineKind::Vce, V(2, 0, 0), entry(IhClient::Legacy, 167, 2)).has_value());
  CHECK(is_fence(route_interrupt(EngineKind::Vce, V(4, 0, 0), entry(IhClient::Vce0, 167, 1)), RingKind::Encode, 0, 1));
  CHECK(!route_interrupt(EngineKind::Vce, V(4, 0, 0), entry(IhClient::Legacy, 167, 1)).has_value());
  CHECK(!route_interrupt(EngineKind::Vce, V(3, 0, 0), entry(IhClient::Legacy, 166, 0)).has_value());
  // VCN 1.0: 124, 119 + i, 126 JPEG.
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(1, 0, 0), entry(IhClient::Vcn, 126)), RingKind::Jpeg, 0, 0));
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(1, 0, 1), entry(IhClient::Vcn, 120)), RingKind::Encode, 0, 1));
  CHECK(!route_interrupt(EngineKind::Vcn, V(1, 0, 0), entry(IhClient::Vcn, 153)).has_value());
  // VCN 2.5: instance 1 on VCN1, JPEG 153.
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(2, 5, 0), entry(IhClient::Vcn1, 124)), RingKind::Decode, 1, 0));
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(2, 5, 0), entry(IhClient::Vcn1, 153)), RingKind::Jpeg, 1, 0));
  CHECK(!route_interrupt(EngineKind::Vcn, V(2, 0, 0), entry(IhClient::Vcn1, 124)).has_value());   // VCN 2.0 has one instance
  // VCN 4.0: 119 is the unified ring; JPEG rings by their sources; no decode ring.
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(4, 0, 0), entry(IhClient::Vcn1, 119)), RingKind::Unified, 1, 0));
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(4, 0, 0), entry(IhClient::Vcn, 153)), RingKind::Jpeg, 0, 0));
  CHECK(!route_interrupt(EngineKind::Vcn, V(4, 0, 0), entry(IhClient::Vcn, 124)).has_value());
  CHECK(!route_interrupt(EngineKind::Vcn, V(4, 0, 0), entry(IhClient::Vcn, 120)).has_value());
  // VCN 4.0.3: one client, the instance from the entry's node; JPEG ring 7 is 175.
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(4, 0, 3), entry(IhClient::Vcn, 119, 0, 3)), RingKind::Unified, 3, 0));
  CHECK(is_fence(route_interrupt(EngineKind::Vcn, V(4, 0, 3), entry(IhClient::Vcn, 175, 0, 1)), RingKind::Jpeg, 1, 7));
  CHECK(!route_interrupt(EngineKind::Vcn, V(4, 0, 3), entry(IhClient::Vcn1, 119)).has_value());
  CHECK(!route_interrupt(EngineKind::Vcn, V(4, 0, 3), entry(IhClient::Vcn, 119, 0, 200)).has_value());
}

void test_poison_and_ignore() {
  const auto p = route_interrupt(EngineKind::Vcn, V(2, 6, 0), entry(IhClient::Vcn1, 161));
  CHECK(p.has_value() && p->action == InterruptAction::Poison && p->poison == PoisonBlock::JpegDecode && p->instance == 1);
  const auto q = route_interrupt(EngineKind::Vcn, V(5, 0, 0), entry(IhClient::Vcn, 160));
  CHECK(q.has_value() && q->action == InterruptAction::Poison && q->poison == PoisonBlock::Vcn);
  const auto e = route_interrupt(EngineKind::Vcn, V(4, 0, 3), entry(IhClient::Vcn, 162, 0, 2));
  CHECK(e.has_value() && e->action == InterruptAction::Poison && e->poison == PoisonBlock::JpegEncode && e->instance == 2);
  // VCN 2.5 (not 2.6) and 3.0 have no poison interrupts.
  CHECK(!route_interrupt(EngineKind::Vcn, V(2, 5, 0), entry(IhClient::Vcn, 160)).has_value());
  CHECK(!route_interrupt(EngineKind::Vcn, V(3, 0, 0), entry(IhClient::Vcn, 161)).has_value());
  // 114, the UVD trap of the unified generations: raised, ignored.
  const auto t = route_interrupt(EngineKind::Vcn, V(4, 0, 0), entry(IhClient::Vcn, kSourceVcnUvdTrap));
  CHECK(t.has_value() && t->action == InterruptAction::Ignore);
  CHECK(!route_interrupt(EngineKind::Vcn, V(3, 0, 0), entry(IhClient::Vcn, kSourceVcnUvdTrap)).has_value());
  CHECK(!route_interrupt(EngineKind::Vcn, V(9, 0, 0), entry(IhClient::Vcn, 119)).has_value());
}

// Every ring ring_interrupt() knows routes back to itself, and a sweep finds no other entry that routes to a fence.
void test_round_trip() {
  const IpVersion vcn[] = {V(1, 0, 0), V(2, 0, 0), V(2, 2, 0), V(2, 5, 0), V(2, 6, 0), V(3, 0, 0), V(3, 0, 33), V(3, 1, 1), V(4, 0, 0),
                           V(4, 0, 3), V(4, 0, 5), V(5, 0, 0), V(5, 0, 1), V(5, 0, 2), V(5, 3, 0)};
  const RingKind kinds[] = {RingKind::Decode, RingKind::Encode, RingKind::Unified, RingKind::Jpeg};
  uint32_t rings_seen = 0;
  for (const IpVersion& v : vcn) {
    uint32_t forward = 0;
    for (RingKind kind : kinds) {
      for (uint32_t instance = 0; instance < 4; ++instance) {
        for (uint32_t ring = 0; ring < 10; ++ring) {
          const Optional<IhSource> s = ring_interrupt(EngineKind::Vcn, v, kind, instance, ring);
          if (!s.has_value()) continue;
          ++forward;
          const auto r = route_interrupt(EngineKind::Vcn, v, entry(s->client, s->source, 0, s->instance_from_node ? instance : 0));
          CHECK(is_fence(r, kind, instance, ring));
        }
      }
    }
    rings_seen += forward;
    // The sweep: every fence answer is a ring that raises exactly that entry.
    uint32_t backward = 0;
    for (IhClient client : {IhClient::Legacy, IhClient::Uvd, IhClient::Uvd1, IhClient::Vce0, IhClient::Vcn, IhClient::Vcn1}) {
      for (uint32_t source = 100; source <= 200; ++source) {
        for (uint32_t node = 0; node < 5; ++node) {
          const auto r = route_interrupt(EngineKind::Vcn, v, entry(client, source, 0, node));
          if (!r.has_value() || r->action != InterruptAction::Fence) continue;
          const Optional<IhSource> s = ring_interrupt(EngineKind::Vcn, v, r->ring_kind, r->instance, r->ring);
          CHECK(s.has_value() && s->client == client && s->source == source);
          backward += s->instance_from_node || node == 0;   // count each ring once
        }
      }
    }
    CHECK_EQ(backward, forward);
  }
  CHECK(rings_seen > 100);
  // UVD and VCE the same way.
  for (const IpVersion& v : {V(3, 1, 0), V(4, 2, 0), V(5, 0, 0), V(6, 0, 0), V(6, 3, 0), V(7, 0, 0), V(7, 2, 0)}) {
    for (RingKind kind : {RingKind::Decode, RingKind::Encode}) {
      for (uint32_t instance = 0; instance < 2; ++instance) {
        for (uint32_t ring = 0; ring < 3; ++ring) {
          const Optional<IhSource> s = ring_interrupt(EngineKind::Uvd, v, kind, instance, ring);
          if (!s.has_value()) continue;
          CHECK(is_fence(route_interrupt(EngineKind::Uvd, v, entry(s->client, s->source)), kind, instance, ring));
        }
      }
    }
  }
  for (const IpVersion& v : {V(1, 0, 0), V(2, 0, 0), V(3, 0, 0), V(3, 4, 0), V(4, 0, 0), V(4, 1, 0)}) {
    for (uint32_t ring = 0; ring < 4; ++ring) {
      const Optional<IhSource> s = ring_interrupt(EngineKind::Vce, v, RingKind::Encode, 0, ring);
      const auto r = route_interrupt(EngineKind::Vce, v, entry(v.major == 4 ? IhClient::Vce0 : IhClient::Legacy, 167, ring));
      CHECK(s.has_value() == r.has_value());
      if (s.has_value()) CHECK(is_fence(r, RingKind::Encode, 0, ring));
    }
  }
}

void test_vce3_ack() {
  RegisterModel mmio{"mmio", 0x40000};
  AmdVideoRegisters regs{mmio};
  CHECK(vce3_acknowledge_trap(regs, V(3, 4, 0)) == EngineStatus::Ok);
  CHECK(mmio.wrote_exactly({{0x8541 * 4, 0x8}}));   // only the trap bit: the other status bits are not cleared with it
  CHECK(vce3_acknowledge_trap(regs, V(2, 0, 0)) == EngineStatus::Unsupported);
  CHECK(vce3_acknowledge_trap(regs, V(4, 0, 0)) == EngineStatus::Unsupported);
  CHECK_EQ(mmio.write_count(), 1);
  RegisterModel small{"small", 0x8000 * 4};
  AmdVideoRegisters small_regs{small};
  CHECK(vce3_acknowledge_trap(small_regs, V(3, 0, 0)) == EngineStatus::RegisterFault);
}

}  // namespace

int main() {
  test_table_rows();
  test_poison_and_ignore();
  test_round_trip();
  test_vce3_ack();
  if (g_failed != 0) {
    printf("AmdVideoInterruptTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoInterruptTest: all passed\n");
  return 0;
}
