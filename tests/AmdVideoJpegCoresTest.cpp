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

// Host test of the multi-ring JPEG blocks of the AMD video unit (AmdVideoJpegCores) against docs/Hardware/AMD/VideoCodecs.md sections 7.9
// and 15.5 and VideoCodecs.Sequences.md 5.3, 6.7 and 6.8: the per-ring register copies (delta(k), checked against the JRBC1..9 registers
// the headers name), the JPEG 4.0.3 instance start with its clock gating, the JPEG 5.0.x start with the address configuration through
// instance 0, the interrupt bits of rings 8 and 9, the doorbells, the stop, the single-core reset and its drain timeout, refused
// configurations, a dead device and register displacements that leave the space.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpegCores.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// VCN segment bases as IP discovery reports them on these parts: segment 1 lies 0x600 dwords above segment 0, which is what makes the
// headers' JRBC1..8 registers (segment 0) the JRBC0 registers displaced by 0x40 x k - 0xc80.
constexpr uint32_t kBase0 = 0x7800, kBase1 = 0x7E00;
const uint32_t kBases[2] = {kBase0, kBase1};
constexpr uint64_t S0(uint32_t dword) { return (uint64_t{kBase0} + dword) * 4; }
constexpr uint64_t S1(uint32_t dword) { return (uint64_t{kBase1} + dword) * 4; }
constexpr uint64_t S1d(uint32_t dword, int32_t delta) { return static_cast<uint64_t>((int64_t{kBase1} + dword + delta) * 4); }

constexpr uint32_t kPgfsm = 0x0, kPgfsmStatus = 0x1, kPower = 0x3, kDb403 = 0x71, kDb50 = 0x68, kGfx8 = 0x607, kGfx10 = 0x60A,
                   kWptr = 0x640, kCntl = 0x641, kRptr = 0x64A, kSize = 0x653, kDrop = 0x663, kVmid = 0x665, kBarLo = 0x669,
                   kBarHi = 0x66A, kStall = 0x67A, kClean = 0x67B, kJmi = 0x6CE, kSysInt = 0x701, kGate = 0x720, kCtrl = 0x721,
                   kCoreRst = 0x72E;

int32_t delta_of(JpegModel model, uint32_t ring) {
  int32_t d = 0;
  if (!jpeg_core_delta(model, ring, &d)) printf("no delta for ring %u\n", ring);
  return d;
}

uint64_t ring_address(uint32_t k) { return 0x8000400000ull + uint64_t{k} * 0x10000; }

AmdVideoJpegCoresConfig config(JpegModel model, uint32_t rings) {
  AmdVideoJpegCoresConfig c;
  c.model = model;
  c.gb_addr_config = 0x242;
  c.rings = rings;
  for (uint32_t k = 0; k < rings; ++k) {
    c.ring[k].address = ring_address(k);
    c.ring[k].bytes = 4096;
    c.ring[k].doorbell = true;
    c.ring[k].doorbell_index = 0x100 + k;
  }
  return c;
}

std::vector<W> ring_writes(JpegModel model, uint32_t k, uint64_t sys_int_after) {
  const int32_t d = delta_of(model, k);
  const uint64_t a = ring_address(k);
  return {{S1(kSysInt), sys_int_after}, {S1d(kVmid, d), 0}, {S1d(kCntl, d), 3}, {S1d(kBarLo, d), static_cast<uint32_t>(a)},
          {S1d(kBarHi, d), a >> 32},    {S1d(kRptr, d), 0}, {S1d(kWptr, d), 0}, {S1d(kCntl, d), 2},
          {S1d(kSize, d), 1024}};
}

struct Bench {
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoJpegCores cores{regs, time};
  Bench() {
    mmio.define(S1(kPgfsm)).on_write([this](uint64_t v) { mmio.poke(S1(kPgfsmStatus), ((v >> 22) & 3) == 2 ? (2u << 22) : 0); });
    mmio.poke(S1(kPgfsmStatus), 2u << 22);
    mmio.poke(S1(kPower), 0x11);
    mmio.poke(S1(kGate), 0x7FF);
    mmio.poke(S1(kCtrl), 0x07FF0000);
    mmio.poke(S1(kJmi), 1);
  }
};

void test_deltas() {
  // delta(k) lands each ring on the registers the headers name for it.
  CHECK_EQ(S1d(kWptr, delta_of(JpegModel::Jpeg403, 1)), S0(reg::vcn403::kUvdJrbc1UvdJrbcRbWptr.dword));
  CHECK(reg::vcn403::kUvdJrbc1UvdJrbcRbWptr.segment == 0);
  for (uint32_t k = 1; k < 8; ++k) {
    CHECK_EQ(S1d(kWptr, delta_of(JpegModel::Jpeg403, k)), S0(0x40 * (k - 1)));
    CHECK_EQ(S1d(kRptr, delta_of(JpegModel::Jpeg403, k)), S0(0x40 * (k - 1) + 0xA));
  }
  CHECK_EQ(S1d(kRptr, delta_of(JpegModel::Jpeg403, 7)), S0(reg::vcn403::kUvdJrbc7UvdJrbcRbRptr.dword));
  namespace l = reg::local::jpeg_v5_0_1;
  CHECK_EQ(S1d(kWptr, delta_of(JpegModel::Jpeg501, 8)), S0(0x1C0));                           // UVD_JRBC8_UVD_JRBC_RB_WPTR, segment 0
  CHECK_EQ(S1d(kWptr, delta_of(JpegModel::Jpeg501, 9)), S1(l::kUvdJrbc9UvdJrbcRbWptr));       // UVD_JRBC9_UVD_JRBC_RB_WPTR, segment 1
  CHECK_EQ(S1d(kRptr, delta_of(JpegModel::Jpeg501, 9)), S1(l::kUvdJrbc9UvdJrbcRbRptr));
  int32_t d = 0;
  CHECK(!jpeg_core_delta(JpegModel::Jpeg403, 8, &d));
  CHECK(!jpeg_core_delta(JpegModel::Jpeg501, 10, &d));
  CHECK(!jpeg_core_delta(JpegModel::Jpeg40, 0, &d));
  // displaced(): the same dword whichever segment expresses it, refused below zero or without a base.
  RegisterModel mmio{"mmio", 0x1000};
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  reg::Reg out{};
  CHECK(regs.displaced(reg::Reg{0x640, 1, false}, -0xC40, &out));
  CHECK(out.segment == 0 && out.dword == 0);
  CHECK(regs.displaced(reg::Reg{0x640, 1, false}, 0x10, &out));
  CHECK(out.segment == 1 && out.dword == 0x650);
  CHECK(!regs.displaced(reg::Reg{0x10, 0, false}, -0x7811, &out));    // below dword 0 of the BAR
  CHECK(!regs.displaced(reg::Reg{0x10, 2, false}, 0, &out));          // no base for segment 2
  CHECK(!regs.displaced(reg::Reg{0x10, 0, true}, 0, &out));           // the UVD context space
  CHECK(regs.displaced(reg::Reg{0x10, 0, false}, -0x10, &out));       // exactly the segment-0 base
  CHECK(out.segment == 0 && out.dword == 0);
  const uint32_t only_high[2] = {0x9000, 0x8000};                     // a result below segment 0's base: expressed against segment 1
  AmdVideoRegisters high{mmio, ArrayView<const uint32_t>(only_high, 2)};
  CHECK(high.displaced(reg::Reg{0x10, 0, false}, -0x800, &out));
  CHECK(out.segment == 1 && out.dword == 0x810);
  CHECK(!high.displaced(reg::Reg{0x10, 1, false}, -0x11, &out));      // below every base
  AmdVideoRegisters flat{mmio};
  CHECK(flat.displaced(reg::Reg{0x100, 0, false}, -0x100, &out));
  CHECK(out.dword == 0);
  CHECK(!flat.displaced(reg::Reg{0x100, 0, false}, -0x101, &out));
  CHECK(!flat.displaced(reg::Reg{0x100, 1, false}, 0, &out));
}

void test_jpeg403_start_stop() {
  Bench b;
  AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 2);
  c.mgcg = true;
  CHECK(b.cores.start(c) == EngineStatus::Ok);
  std::vector<W> expected = {
      {S1(kPgfsm), 0x400000},              // UVDJ on, the value alone
      {S1(kPower), 0x10},                  // anti-hang off
      {S1(kCtrl), 0x07FD0083},             // DYN_CLOCK_MODE, JPEG1_DEC_MODE (JPEG0_DEC_MODE << 1) cleared, delays 1 and 4
      {S1(kGate), 0x1FC},                  // JMCIF, JRBBM and the decoders of rings 0 and 1
      {S1(kGfx8), 0x242}, {S1(kGfx10), 0x242},
      {S1(kJmi), 0},
  };
  for (const W& w : ring_writes(JpegModel::Jpeg403, 0, 0x100)) expected.push_back(w);
  for (const W& w : ring_writes(JpegModel::Jpeg403, 1, 0x300)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(b.cores.read_wptr(JpegModel::Jpeg403, 1), 0);
  // Stop: JMI reset, clock gating on (mode bit back), anti-hang on; no tile gating.
  const uint64_t from = b.mmio.write_count();
  CHECK(b.cores.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{S1(kJmi), 1}, {S1(kCtrl), 0x07FF0083}, {S1(kGate), 0x7FF}, {S1(kPower), 0x11}}, from));
  // Without MGCG only the delays move.
  Bench n;
  c.mgcg = false;
  n.mmio.poke(S1(kCtrl), 0x1);
  CHECK(n.cores.start(c) == EngineStatus::Ok);
  CHECK_EQ(n.mmio.writes_to(S1(kCtrl)).at(0), 0x83);
}

void test_jpeg501_start() {
  Bench b;
  RegisterModel inst0_mmio{"instance0", 0x40000};
  AmdVideoRegisters inst0{inst0_mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg501, 10);
  c.instance0 = &inst0;
  b.mmio.poke(S1(kSysInt), 0);
  CHECK(b.cores.start(c) == EngineStatus::Ok);
  std::vector<W> expected = {{S1(kPower), 0x10}, {S1(kPower), 0x0}, {S1(kJmi), 0}};   // no PGFSM, no clock gating; GFX10 elsewhere
  uint64_t sys = 0;
  for (uint32_t k = 0; k < 10; ++k) {
    sys |= k < 8 ? (0x100u << k) : (0x100u << (k + 12));   // rings 8 and 9: bits 28 and 29
    for (const W& w : ring_writes(JpegModel::Jpeg501, k, sys)) expected.push_back(w);
  }
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(sys, 0x3000FF00);
  CHECK(inst0_mmio.wrote_exactly({{S1(kGfx10), 0x242}}));
  // Instance 0 itself writes its own GFX10.
  Bench self;
  c.instance0 = nullptr;
  CHECK(self.cores.start(c) == EngineStatus::Ok);
  CHECK_EQ(self.mmio.writes_to(S1(kGfx10)).size(), 1);
  // Deinit: JMI reset, anti-hang on.
  const uint64_t from = b.mmio.write_count();
  CHECK(b.cores.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{S1(kJmi), 1}, {S1(kPower), 0x1}}, from));
}

void test_doorbells() {
  {
    Bench b;
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 3);
    c.ring[1].doorbell = false;
    CHECK(b.cores.program_doorbells(c) == EngineStatus::Ok);
    // Ring 0 at VCN_JPEG_DB_CTRL, ring 2 at 2 - 0x15 dwords from it.
    CHECK(b.mmio.wrote_exactly({{S1(kDb403), 0x40000400}, {S1d(kDb403, 2 - 0x15), 0x40000408}}));
  }
  {
    Bench b;
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg501, 10);
    CHECK(b.cores.program_doorbells(c) == EngineStatus::Ok);
    std::vector<W> expected;
    for (uint32_t k = 0; k < 10; ++k) expected.push_back({S1(kDb50 + k), 0x40000000u | ((0x100 + k) << 2)});
    CHECK(b.mmio.wrote_exactly(expected));
  }
}

void test_core_reset() {
  {
    // Ring 3 of 4.0.3: stall the five clients, wait clean, drop, reset core 3, release, then the ring again.
    Bench b;
    const int32_t d = delta_of(JpegModel::Jpeg403, 3);
    b.mmio.define(S1d(kStall, d)).on_write([&b, d](uint64_t v) { b.mmio.poke(S1d(kClean, d), v == 0x1F ? 0x1F : 0); });
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 4);
    b.mmio.poke(S1(kSysInt), 0xF00);
    CHECK(b.cores.core_reset(c, 3) == EngineStatus::Ok);
    std::vector<W> expected = {{S1d(kStall, d), 0x1F}, {S1d(kDrop, d), 0x1F}, {S1(kCoreRst), 0x8}, {S1d(kStall, d), 0},
                               {S1d(kDrop, d), 0},     {S1(kCoreRst), 0}};
    for (const W& w : ring_writes(JpegModel::Jpeg403, 3, 0xF00)) expected.push_back(w);
    CHECK(b.mmio.wrote_exactly(expected));
    if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  }
  {
    // Ring 0 of 5.0.x uses the JMI0 copies themselves.
    Bench b;
    b.mmio.define(S1(kStall)).on_write([&b](uint64_t v) { b.mmio.poke(S1(kClean), v == 0x1F ? 0x3F : 0x20); });
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg501, 1);
    CHECK(b.cores.core_reset(c, 0) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_in_order({{S1(kStall), 0x1F}, {S1(kDrop), 0x1F}, {S1(kCoreRst), 0x1}, {S1(kStall), 0}, {S1(kDrop), 0},
                                 {S1(kCoreRst), 0}, {S1(kSize), 1024}}));
  }
  {
    // The clients never drain: Busy after the SOC15 poll, the stall released, no drop and no core reset.
    Bench b;
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 2);
    b.mmio.poke(S1d(kClean, delta_of(JpegModel::Jpeg403, 1)), 0x0F);
    CHECK(b.cores.core_reset(c, 1) == EngineStatus::Busy);
    const int32_t d = delta_of(JpegModel::Jpeg403, 1);
    CHECK(b.mmio.wrote_exactly({{S1d(kStall, d), 0x1F}, {S1d(kStall, d), 0}}));
    CHECK_EQ(b.time.total_delay_us(), 99999);
    CHECK(b.cores.core_reset(c, 2) == EngineStatus::BadConfig);   // only two rings
  }
}

void test_failures() {
  {
    Bench b;
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 8);
    CHECK(b.cores.check(c) == EngineStatus::Ok);
    c.rings = 9;
    CHECK(b.cores.check(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg501, 10);
    CHECK(b.cores.check(c) == EngineStatus::Ok);
    c.rings = 0;
    CHECK(b.cores.check(c) == EngineStatus::BadConfig);
    CHECK(b.cores.stop(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg403, 2);
    c.ring[1].address += 32;
    CHECK(b.cores.start(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg403, 2);
    c.ring[0].bytes = 0x400000;
    CHECK(b.cores.check(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg403, 2);
    c.ring[1].doorbell_index = 1u << 26;
    CHECK(b.cores.program_doorbells(c) == EngineStatus::BadConfig);
    c = config(JpegModel::Jpeg403, 2);
    CHECK(b.cores.start_ring(c, 2) == EngineStatus::BadConfig);
    c.model = JpegModel::Jpeg40;
    CHECK(b.cores.check(c) == EngineStatus::Unsupported);
    CHECK(b.cores.stop(c) == EngineStatus::Unsupported);
    CHECK(b.cores.start_ring(c, 0) == EngineStatus::Unsupported);
    CHECK(b.cores.core_reset(c, 0) == EngineStatus::Unsupported);
    CHECK_EQ(b.cores.read_wptr(JpegModel::Jpeg40, 0), 0xFFFFFFFFu);
    CHECK_EQ(b.mmio.write_count(), 0);
  }
  {
    // UVDJ never powers up: PowerTimeout, nothing after the config write.
    Bench b;
    b.mmio.define(S1(kPgfsmStatus)).on_read([](uint64_t) { return uint64_t{1u << 22}; });
    CHECK(b.cores.start(config(JpegModel::Jpeg403, 1)) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.write_count(), 1);
  }
  {
    Bench b;
    b.mmio.set_dead(true);
    CHECK(b.cores.start(config(JpegModel::Jpeg403, 1)) == EngineStatus::PowerTimeout);
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 1);
    CHECK(b.cores.core_reset(c, 0) == EngineStatus::Busy);   // a dead device never reports its clients clean
  }
  {
    // A space too short for segment 1: every register faults.
    RegisterModel mmio{"short", (uint64_t{kBase1} + 0x100) * 4};
    drivertest::FakeDriverTime time;
    AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
    AmdVideoJpegCores cores{regs, time};
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg501, 2);
    CHECK(cores.start(c) == EngineStatus::RegisterFault);
    CHECK(cores.stop(c) == EngineStatus::RegisterFault);
    CHECK(cores.program_doorbells(c) == EngineStatus::Ok);   // VCN_JPEG_DB_CTRL (0x68, 0x69) lies inside
    CHECK(cores.start_ring(c, 1) == EngineStatus::RegisterFault);
    // Instance 0's space faults too.
    RegisterModel other{"other", 0x100};
    AmdVideoRegisters inst0{other, ArrayView<const uint32_t>(kBases, 2)};
    RegisterModel full{"full", 0x40000};
    AmdVideoRegisters regs_full{full, ArrayView<const uint32_t>(kBases, 2)};
    AmdVideoJpegCores cores_full{regs_full, time};
    c.instance0 = &inst0;
    CHECK(cores_full.start(c) == EngineStatus::RegisterFault);
  }
  {
    // Bases so low that ring 1's copies would lie below dword 0: refused before anything is written.
    RegisterModel mmio{"mmio", 0x40000};
    drivertest::FakeDriverTime time;
    const uint32_t low[2] = {0x0, 0x100};
    AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(low, 2)};
    AmdVideoJpegCores cores{regs, time};
    AmdVideoJpegCoresConfig c = config(JpegModel::Jpeg403, 2);
    CHECK(cores.start_ring(c, 1) == EngineStatus::RegisterFault);
    CHECK(cores.core_reset(c, 1) == EngineStatus::RegisterFault);
    CHECK_EQ(cores.read_wptr(JpegModel::Jpeg403, 1), 0xFFFFFFFFu);
    CHECK_EQ(mmio.write_count(), 0);
    // Ring 1's doorbell control (0x71 + 1 - 0x15 dwords above segment 1's base) is still reachable.
    CHECK(cores.program_doorbells(c) == EngineStatus::Ok);
    CHECK(mmio.wrote_exactly({{(0x100 + 0x71) * 4, 0x40000400}, {(0x100 + 0x5D) * 4, 0x40000404}}));
    const uint32_t lower[2] = {0x0, 0x10};
    AmdVideoRegisters regs_lower{mmio, ArrayView<const uint32_t>(lower, 2)};
    AmdVideoJpegCores cores_lower{regs_lower, time};
    CHECK(cores_lower.program_doorbells(c) == EngineStatus::Ok);   // 0x10 + 0x5D: still above 0
    const uint32_t none[1] = {0x100};                               // no segment-1 base at all
    AmdVideoRegisters regs_none{mmio, ArrayView<const uint32_t>(none, 1)};
    AmdVideoJpegCores cores_none{regs_none, time};
    CHECK(cores_none.program_doorbells(c) == EngineStatus::RegisterFault);
  }
}

}  // namespace

int main() {
  test_deltas();
  test_jpeg403_start_stop();
  test_jpeg501_start();
  test_doorbells();
  test_core_reset();
  test_failures();
  if (g_failed != 0) {
    printf("AmdVideoJpegCoresTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoJpegCoresTest: all passed\n");
  return 0;
}
