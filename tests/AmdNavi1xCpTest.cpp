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

// Host test of the Navi 1x command-processor registers (Navi1x.md 7.8, 7.9) against a register model: halt and release of graphics
// (CP_STAT busy until late, never idle) and compute, the KIQ selection with its two writes, the legacy context registers, direct
// microcode loading for all four engines (cache invalidation, kept bits, the jump-table stream, a cache that never completes, bad
// arguments writing nothing), and the legacy ring's exact register sequence with the 1 ms wait and its argument checks.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xCp.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_halt() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kCpMeCntl, 0x00000110u);
  CHECK(cp_gfx_halt(d.gc, true) == CpStatus::kOk);
  CHECK(d.bar.peek(reg::gc::kCpMeCntl) == (0x00000110u | 1u << 24 | 1u << 26 | 1u << 28));
  CHECK(d.bar.read_count(reg::gc::kCpStat) == 0);
  d.bar.poke(reg::gc::kCpStat, 0x80000000u);
  d.time.at(20, [&] { d.bar.poke(reg::gc::kCpStat, 0); });
  CHECK(cp_gfx_halt(d.gc, false) == CpStatus::kOk);
  CHECK(d.bar.peek(reg::gc::kCpMeCntl) == 0x00000110u);
  FakeAmdNavi1xDevice busy;
  busy.bar.poke(reg::gc::kCpStat, 1);
  CHECK(cp_gfx_halt(busy.gc, false) == CpStatus::kBusy && busy.time.total_delay_us() >= kCpIdleTimeoutUs);
  FakeAmdNavi1xDevice c;
  cp_compute_halt(c.gc, true);
  CHECK(c.bar.peek(reg::gc::kCpMecCntl) == 0x50000000u && c.time.total_delay_us() == kComputeHaltWaitUs);
  cp_compute_halt(c.gc, false);
  CHECK(c.bar.writes_to(reg::gc::kCpMecCntl) == std::vector<uint64_t>({0x50000000u, 0}));
}

void test_kiq_and_context() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kRlcCpSchedulers, 0xABCDEF00u);
  CHECK(kiq_select(d.gc, 1, 3, 0));
  CHECK(kiq_scheduler_value(1, 3, 0) == 0x38);
  CHECK(d.bar.writes_to(reg::gc::kRlcCpSchedulers) == std::vector<uint64_t>({0xABCDEF38u, 0xABCDEFB8u}));
  d.bar.clear_log();
  CHECK(!kiq_select(d.gc, 4, 0, 0) && !kiq_select(d.gc, 1, 4, 0) && !kiq_select(d.gc, 1, 0, 8));
  CHECK(d.bar.write_count() == 0);
  cp_legacy_context(d.gc);
  CHECK(d.bar.wrote_exactly({{reg::gc::kCpMaxContext, 7}, {reg::gc::kCpDeviceId, 1}}));
}

void test_load_engines() {
  const CpEngineId engines[] = {CpEngineId::kPfp, CpEngineId::kCe, CpEngineId::kMe, CpEngineId::kMec};
  const uint32_t op_cntl[] = {0x3E10C, 0x3E12C, 0x3E11C, 0x3E13C};
  for (uint32_t i = 0; i < 4; ++i) {
    const CpEngineRegisters r = cp_engine_registers(engines[i]);
    CHECK(r.ic_op_cntl == op_cntl[i]);
    FakeAmdNavi1xDevice d;
    // The cache reports completion 3 us after the invalidate.
    d.bar.define(r.ic_op_cntl).on_write([&, r](uint64_t v) {
      if (v & 1) d.time.at(3, [&, r] { d.bar.poke(r.ic_op_cntl, 2); });
    });
    d.bar.poke(r.ic_base_cntl, 0x0300000Fu | 1u << 23 | 0x40);   // VMID 0xF, CACHE_POLICY 3, EXE_DISABLE, and an unrelated bit 6
    const uint8_t jt[] = {1, 0, 0, 0, 0x78, 0x56, 0x34, 0x12};
    CHECK(cp_load_engine(d.gc, engines[i], 0x0000008012345000ull, ConstByteView(jt), 0x5B) == CpStatus::kOk);
    CHECK(d.bar.peek(r.ic_base_cntl) == (0x40u | 0x10u));   // only ADDRESS_CLAMP of the four fields, bit 6 kept
    CHECK(d.bar.peek(r.ic_base_lo) == 0x12345000u && d.bar.peek(r.ic_base_hi) == 0x80u);
    CHECK(d.bar.writes_to(r.ucode_addr) == std::vector<uint64_t>({0, 0x5B}));
    CHECK(d.bar.writes_to(r.ucode_data) == std::vector<uint64_t>({1, 0x12345678u}));
    CHECK(d.bar.wrote_in_order({{r.ic_op_cntl, 1}, {r.ic_base_lo, 0x12345000u}, {r.ucode_addr, 0}, {r.ucode_data, 1}, {r.ucode_addr, 0x5B}}));
  }
  // A cache that never completes: nothing after the invalidate.
  FakeAmdNavi1xDevice d;
  const CpEngineRegisters r = cp_engine_registers(CpEngineId::kMe);
  CHECK(cp_load_engine(d.gc, CpEngineId::kMe, 0x1000, ConstByteView(), 1) == CpStatus::kCacheTimeout);
  CHECK(d.bar.writes_to(r.ic_base_lo).empty() && d.time.total_delay_us() >= kCacheInvalidateTimeoutUs);
  // Bad arguments.
  FakeAmdNavi1xDevice b;
  const uint8_t odd[] = {1, 2, 3};
  CHECK(cp_load_engine(b.gc, CpEngineId::kPfp, 0x1800, ConstByteView(), 1) == CpStatus::kBadArgument);
  CHECK(cp_load_engine(b.gc, CpEngineId::kPfp, 0x1000, ConstByteView(odd), 1) == CpStatus::kBadArgument);
  CHECK(b.bar.write_count() == 0);
}

void test_legacy_ring() {
  uint32_t cntl = 0;
  CHECK(legacy_ring_cntl(64 * 1024, &cntl) && cntl == (13u | 11u << 8));
  CHECK(legacy_ring_cntl(32, &cntl) && cntl == 2u);
  CHECK(legacy_ring_cntl(4u << 20, &cntl) && cntl == (19u | 17u << 8));
  CHECK(!legacy_ring_cntl(16, &cntl) && cntl == 0);
  CHECK(!legacy_ring_cntl(8u << 20, &cntl) && !legacy_ring_cntl(3 * 4096, &cntl) && !legacy_ring_cntl(0, &cntl));
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kCpRbDoorbellControl, 0x2);   // DOORBELL_BIF_DROP kept
  LegacyRing ring;
  ring.ring_address = 0x0000012345678900ull;
  ring.ring_bytes = 64 * 1024;
  ring.rptr_address = 0x0000ABCD00001004ull;
  ring.wptr_poll_address = 0x0000ABCD00001008ull;
  ring.doorbell_index = 0x10;
  CHECK(cp_program_legacy_ring(d.gc, ring) == CpStatus::kOk);
  const uint32_t c = 13u | 11u << 8;
  CHECK(d.bar.wrote_exactly({{reg::gc::kCpRbWptrDelay, 0},
                             {reg::gc::kCpRbVmid, 0},
                             {reg::gc::kCpRb0Cntl, c},
                             {reg::gc::kCpRb0Wptr, 0},
                             {reg::gc::kCpRb0WptrHi, 0},
                             {reg::gc::kCpRb0RptrAddr, 0x00001004u},
                             {reg::gc::kCpRb0RptrAddrHi, 0xABCDu},
                             {reg::gc::kCpRbWptrPollAddrLo, 0x00001008u},
                             {reg::gc::kCpRbWptrPollAddrHi, 0xABCDu},
                             {reg::gc::kCpRb0Cntl, c},
                             {reg::gc::kCpRb0Base, 0x23456789u},
                             {reg::gc::kCpRb0BaseHi, 0x01u},
                             {reg::gc::kCpRbDoorbellControl, 0x2u | 0x10u << 2 | 1u << 30},
                             {reg::gc::kCpRbDoorbellRangeLower, 0x10u << 2},
                             {reg::gc::kCpRbDoorbellRangeUpper, 0x0FFFFFFCu},
                             {reg::gc::kCpRbActive, 1}}));
  CHECK(d.time.total_delay_us() == kLegacyRingSettleUs);
  // Bad arguments write nothing.
  const auto refuses = [](LegacyRing bad) {
    FakeAmdNavi1xDevice e;
    return cp_program_legacy_ring(e.gc, bad) == CpStatus::kBadArgument && e.bar.write_count() == 0;
  };
  LegacyRing bad = ring;
  bad.ring_address += 0x80;
  CHECK(refuses(bad));
  bad = ring, bad.ring_bytes = 5000;
  CHECK(refuses(bad));
  bad = ring, bad.rptr_address += 2;
  CHECK(refuses(bad));
  bad = ring, bad.wptr_poll_address += 1;
  CHECK(refuses(bad));
  bad = ring, bad.doorbell_index = 1u << 26;
  CHECK(refuses(bad));
}

}  // namespace

int main() {
  test_halt();
  test_kiq_and_context();
  test_load_engines();
  test_legacy_ring();
  if (g_failed != 0) {
    printf("AmdNavi1xCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xCpTest: all passed\n");
  return 0;
}
