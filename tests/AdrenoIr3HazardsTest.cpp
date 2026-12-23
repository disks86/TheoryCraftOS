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

// Host test of the ir3 hazard rules (AdrenoIr3Hazards) against the tables of docs/Hardware/Qualcomm/Ir3ShaderIsa.md section 6.1.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Hazards.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

uint32_t delay(const ChipInfo& c, Encoding producer, Encoding consumer, uint8_t source = 1) {
  DelayQuery q;
  q.producer = producer;
  q.consumer = consumer;
  q.source = source;
  return required_delay(c, q);
}

void test_delays() {
  const ChipInfo a530 = chip(0x05030000), a630 = chip(0x06030001), a650 = chip(0x06050002), a730 = chip(0x07030001),
                 a830 = chip(0x44050001);
  // ALU -> ALU: 3, A7xx 2; ALU -> other: 6, A7xx 5; A8xx back to the A6xx numbers.
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::MulF), 3);
  CHECK_EQ(delay(a730, Encoding::AddF, Encoding::MulF), 2);
  CHECK_EQ(delay(a830, Encoding::AddF, Encoding::MulF), 3);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::Rcp), 6);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::Sam), 6);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::Br), 6);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::Ldg), 6);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::Bar), 6);
  CHECK_EQ(delay(a730, Encoding::AddF, Encoding::Rcp), 5);
  CHECK_EQ(delay(a530, Encoding::MovGpr, Encoding::MadF32), 3);
  // Source 3 of mad* is read late: 2 less (A7xx 1 less); sources 1 and 2 are not.
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::MadF32, 3), 1);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::MadshM16, 3), 1);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::MadF32, 2), 3);
  CHECK_EQ(delay(a730, Encoding::AddF, Encoding::MadF32, 3), 1);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::SelB32, 3), 3);   // not a mad
  // end and chmask need nothing; non-ALU producers have no fixed delay.
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::End), 0);
  CHECK_EQ(delay(a630, Encoding::AddF, Encoding::Chmask), 0);
  CHECK_EQ(delay(a630, Encoding::Rcp, Encoding::AddF), 0);
  CHECK_EQ(delay(a630, Encoding::Sam, Encoding::AddF), 0);
  // Half/full mismatch on merged registers: +3 for an ALU consumer.
  DelayQuery q;
  q.producer = Encoding::AddF;
  q.consumer = Encoding::MulF;
  q.half_full_mismatch = true;
  CHECK_EQ(required_delay(a630, q), 6);
  CHECK_EQ(required_delay(a730, q), 5);
  CHECK_EQ(required_delay(a530, q), 3);   // separate files before A6xx
  // a0.x/a1.x written by mov/mova: 6 (A7xx 5) for any consumer.
  q = DelayQuery{};
  q.producer = Encoding::MovGpr;
  q.consumer = Encoding::AddF;
  q.address_register = true;
  CHECK_EQ(required_delay(a530, q), 6);
  CHECK_EQ(required_delay(a730, q), 5);
  // Scalar ALU on A6xx gen3+.
  q = DelayQuery{};
  q.producer = Encoding::AddF;
  q.consumer = Encoding::AddF;
  q.scalar_alu_same_size = true;
  CHECK_EQ(required_delay(a650, q), 0);
  CHECK_EQ(required_delay(a630, q), 3);
}

void test_sync_classes() {
  CHECK(result_sync(Encoding::Rcp) == Sync::Short);
  CHECK(result_sync(Encoding::Ldl) == Sync::Short);
  CHECK(result_sync(Encoding::Ldlv) == Sync::Short);
  CHECK(result_sync(Encoding::Ldlw) == Sync::Short);
  CHECK(result_sync(Encoding::AtomicAdd) == Sync::Short);
  CHECK(result_sync(Encoding::Shfl) == Sync::Short);
  CHECK(result_sync(Encoding::Stc) == Sync::Short);
  CHECK(result_sync(Encoding::Resinfo) == Sync::Short);
  CHECK(result_sync(Encoding::Resinfo, false) == Sync::None);
  CHECK(result_sync(Encoding::Sam) == Sync::Long);
  CHECK(result_sync(Encoding::Isam) == Sync::Long);
  CHECK(result_sync(Encoding::Ldg) == Sync::Long);
  CHECK(result_sync(Encoding::LdgK) == Sync::Long);
  CHECK(result_sync(Encoding::LdcK) == Sync::Long);
  CHECK(result_sync(Encoding::LdcA6p) == Sync::Long);
  CHECK(result_sync(Encoding::LdcA6p, false) == Sync::None);
  CHECK(result_sync(Encoding::Ldp) == Sync::Long);
  CHECK(result_sync(Encoding::LdibB) == Sync::Long);
  CHECK(result_sync(Encoding::AtomicGAdd) == Sync::Long);
  CHECK(result_sync(Encoding::AtomicBXor) == Sync::Long);
  CHECK(result_sync(Encoding::RayIntersection) == Sync::Long);
  CHECK(result_sync(Encoding::AddF) == Sync::None);
  CHECK(result_sync(Encoding::Stg) == Sync::None);
  CHECK(result_sync(Encoding::Getwid) == Sync::None);
  CHECK(result_sync(static_cast<Encoding>(kEncodingCount)) == Sync::None);
  CHECK(write_after_read_sync(Encoding::Sam) == Sync::Long);
  CHECK(write_after_read_sync(Encoding::Stg) == Sync::Short);
  CHECK(write_after_read_sync(Encoding::Stc) == Sync::Short);
  CHECK(write_after_read_sync(Encoding::Rcp) == Sync::Short);
  CHECK(write_after_read_sync(Encoding::AddF) == Sync::None);
  CHECK(has_ss_bit(Encoding::Nop) && has_ss_bit(Encoding::Rcp) && has_ss_bit(Encoding::Bar));
  CHECK(!has_ss_bit(Encoding::Sam) && !has_ss_bit(Encoding::Ldg));
  // The (ss) bit really is in the encodings that claim it, at bit 44, and absent from cat5/cat6.
  for (uint32_t i = 0; i < kEncodingCount; ++i) {
    const Encoding e = static_cast<Encoding>(i);
    const FieldInfo* ss = find_field(e, Field::Ss, false);
    if (has_ss_bit(e)) CHECK(ss != nullptr && ss->low == 44);
    else CHECK(ss == nullptr);
  }
}

void test_nops() {
  const ChipInfo a530 = chip(0x05030000), a630 = chip(0x06030001);
  uint64_t w = 0;
  CHECK(nop_for_slots(1, &w));
  CHECK_EQ(w, 0);
  CHECK(nop_for_slots(6, &w));
  CHECK_EQ(w, uint64_t{5} << 40);
  CHECK(decode(w, 6).encoding == Encoding::Nop);
  CHECK(!nop_for_slots(0, &w));
  CHECK(!nop_for_slots(7, &w));
  // (nop3) on add.f: bits 43 and 51; on mad.f32: bits 43 and 15.
  uint64_t add = kEncodingValue[static_cast<uint16_t>(Encoding::AddF)];
  CHECK(set_nop_modifier(a630, Encoding::AddF, 3, &add));
  CHECK_EQ(add, kEncodingValue[static_cast<uint16_t>(Encoding::AddF)] | (uint64_t{1} << 43) | (uint64_t{1} << 51));
  CHECK_EQ(nop_modifier(a630, Encoding::AddF, add), 3);
  CHECK(decode(add, 6).encoding == Encoding::AddF);
  uint64_t mad = kEncodingValue[static_cast<uint16_t>(Encoding::MadF32)];
  CHECK(set_nop_modifier(a630, Encoding::MadF32, 2, &mad));
  CHECK_EQ(mad, kEncodingValue[static_cast<uint16_t>(Encoding::MadF32)] | (uint64_t{1} << 15));
  CHECK_EQ(nop_modifier(a630, Encoding::MadF32, mad), 2);
  // Refused: before A6xx, other categories, N > 3, with a repeat, bits already set.
  uint64_t x = kEncodingValue[static_cast<uint16_t>(Encoding::AddF)];
  CHECK(!set_nop_modifier(a530, Encoding::AddF, 1, &x));
  CHECK(!set_nop_modifier(a630, Encoding::Rcp, 1, &x));
  CHECK(!set_nop_modifier(a630, Encoding::AddF, 4, &x));
  uint64_t rpt = x | (uint64_t{1} << 40);
  CHECK(!set_nop_modifier(a630, Encoding::AddF, 1, &rpt));
  CHECK_EQ(nop_modifier(a630, Encoding::AddF, rpt | (uint64_t{1} << 43)), 0);   // with a repeat the bit is a relative source
  CHECK(!set_nop_modifier(a630, Encoding::AddF, 1, &add));
  CHECK_EQ(x, kEncodingValue[static_cast<uint16_t>(Encoding::AddF)]);
}

void test_soft_latencies() {
  CHECK_EQ(soft_latency(Encoding::Rcp, false, 1), 10);
  CHECK_EQ(soft_latency(Encoding::Ldl, true, 1), 10);
  CHECK_EQ(soft_latency(Encoding::Shfl, false, 1), 6);
  CHECK_EQ(soft_latency(Encoding::Sam, false, 3), 62);
  CHECK_EQ(soft_latency(Encoding::Sam, true, 4), 39);
  CHECK_EQ(soft_latency(Encoding::Sam, false, 9), 64);   // clamped to 4 components
  CHECK_EQ(soft_latency(Encoding::LdcA6p, false, 2), 26);
  CHECK_EQ(soft_latency(Encoding::LdcA6p, true, 2), 18);
  CHECK_EQ(soft_latency(Encoding::Ldg, false, 4), 113);
  CHECK_EQ(soft_latency(Encoding::Ldg, true, 4), 88);
  CHECK_EQ(soft_latency(Encoding::AddF, true, 1), 0);
}

}  // namespace

int main() {
  test_delays();
  test_sync_classes();
  test_nops();
  test_soft_latencies();
  if (g_failed) {
    printf("AdrenoIr3HazardsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3HazardsTest: all passed\n");
  return 0;
}
