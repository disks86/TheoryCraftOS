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

// The Gen11 OA unit (docs/Hardware/Intel/Gen11IceLake.md 17; the generic OA programming of Gen9Skylake.md 15.7 and Gen8Broadwell.md
// 17.1):
//  - report sizes, the OABUFFER and OACTXCONTROL values, the registers a metric set may write, the LRI batches of a set;
//  - the context image slots at 0x124 and 0x78E + 2n, checked against the saved register address, and the running-context LRI;
//  - a stream on the register model: the NOA enable in RPM_CONFIG1 bit 9, the buffer initialisation order, OACONTROL, reports read
//    between head and tail (reports not yet landed left for later, consumed ones cleared, the head written), the lost-report and
//    overflow recoveries, the disable with its 50 ms wait, and the failures (busy, dead, a tail outside the buffer, a wedged well).
#include <stdio.h>
#include <vector>
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclOa.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;

namespace {

IclDevice make() {
  IclDevice d;
  (void)identify(0x8086, 0x8A52, 7, &d);
  return d;
}

// The OA registers' writes, in order (the uncore's forcewake writes left out).
std::vector<drivertest::RegisterModel::Write> oa_writes(drivertest::RegisterModel& r) {
  std::vector<drivertest::RegisterModel::Write> out;
  for (const auto& w : r.writes()) {
    const uint64_t o = w.offset;
    if ((o >= 0x2B00 && o <= 0x2B14) || o == 0x23B4 || o == 0x2364 || o == kRpmConfig1) out.push_back(w);
  }
  return out;
}

void put32(std::vector<uint8_t>& m, uint32_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) m[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

}  // namespace

static void test_values() {
  CHECK(oa_report_bytes(OaFormat::A12) == 64 && oa_report_bytes(OaFormat::A12B8C8) == 128);
  CHECK(oa_report_bytes(OaFormat::A32u40A4u32B8C8) == 256 && oa_report_bytes(OaFormat::C4B8) == 64);
  CHECK(oa_report_bytes(static_cast<OaFormat>(1)) == 0);
  uint32_t v = 0;
  CHECK(oa_buffer_value(0x1000000, 16u << 20, &v) == MemStatus::Ok && v == 0x01000039u);
  CHECK(oa_buffer_value(0x20000, 128u << 10, &v) == MemStatus::Ok && v == 0x00020001u);
  CHECK(oa_buffer_value(0x40000, 256u << 10, &v) == MemStatus::Ok && v == 0x00040009u);
  CHECK(oa_buffer_value(0x60000, 128u << 10, &v) == MemStatus::Ok && v == 0x00060001u);
  CHECK(oa_buffer_value(0x60000, 256u << 10, &v) == MemStatus::BadArgument);   // not aligned to its size
  CHECK(oa_buffer_value(0, 64u << 10, &v) == MemStatus::BadArgument);
  CHECK(oa_buffer_value(0, 32u << 20, &v) == MemStatus::BadArgument);
  CHECK(oa_buffer_value(0, 3u << 17, &v) == MemStatus::BadArgument);
  CHECK(oa_buffer_value(0x100000000ull, 128u << 10, &v) == MemStatus::BadArgument);
  CHECK(oa_buffer_value(0xFF000000u, 16u << 20, &v) == MemStatus::Ok && v == 0xFF000039u);
  CHECK(oa_context_control(true, 16, &v) == MemStatus::Ok && v == 0x43u);
  CHECK(oa_context_control(false, 0, &v) == MemStatus::Ok && v == 0x1u);
  CHECK(oa_context_control(true, 31, &v) == MemStatus::Ok && v == 0x7Fu);
  CHECK(oa_context_control(true, 32, &v) == MemStatus::BadArgument);
}

static void test_metric_set() {
  CHECK(oa_mux_register_allowed(0x9888) && oa_mux_register_allowed(0x91B8) && oa_mux_register_allowed(0x91BC));
  CHECK(oa_mux_register_allowed(0x91C8) && oa_mux_register_allowed(0x91DC));
  CHECK(!oa_mux_register_allowed(0x91E0) && !oa_mux_register_allowed(0x91B4) && !oa_mux_register_allowed(0x9840));
  CHECK(!oa_mux_register_allowed(0x2B00) && !oa_mux_register_allowed(0xD04));
  CHECK(oa_b_counter_register_allowed(0x2710) && oa_b_counter_register_allowed(0x272C) && oa_b_counter_register_allowed(0x2740));
  CHECK(oa_b_counter_register_allowed(0x275C) && oa_b_counter_register_allowed(0x2770) && oa_b_counter_register_allowed(0x27AC));
  CHECK(!oa_b_counter_register_allowed(0x2730) && !oa_b_counter_register_allowed(0x2760) && !oa_b_counter_register_allowed(0x27B0));
  CHECK(!oa_b_counter_register_allowed(0x270C));
  for (uint32_t r : {0xE458u, 0xE558u, 0xE658u, 0xE758u, 0xE45Cu, 0xE55Cu, 0xE65Cu}) CHECK(oa_flex_register_allowed(r));
  CHECK(!oa_flex_register_allowed(0xE75C) && !oa_flex_register_allowed(0xE460));

  std::vector<RegisterWrite> mux;
  for (uint32_t i = 0; i < 130; ++i) mux.push_back({0x9888, 0x10000000u + i});
  const RegisterWrite b[] = {{0x2710, 0}, {0x2714, 0x800000}};
  const RegisterWrite flex[] = {{0xE458, 0x5004}, {0xE558, 0x10003}};
  OaMetricSet set{ArrayView<const RegisterWrite>(mux.data(), mux.size()), ArrayView<const RegisterWrite>(b),
                  ArrayView<const RegisterWrite>(flex)};
  CHECK(check_metric_set(set) == MemStatus::Ok);
  std::vector<uint32_t> space(400, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(emit_metric_set(w, set) == MemStatus::Ok);
  // mux: 126 then 4 (the stream in order, repeated writes to 0x9888 kept), then B, then flex.
  CHECK(w.count() == (1 + 252) + (1 + 8) + (1 + 4) + (1 + 4));
  CHECK(space[0] == 0x110000FBu && space[1] == 0x9888 && space[2] == 0x10000000u && space[252] == 0x1000007Du);
  CHECK(space[253] == 0x11000007u && space[254] == 0x9888 && space[255] == 0x1000007Eu);
  CHECK(space[262] == 0x11000003u && space[263] == 0x2710 && space[265] == 0x2714 && space[266] == 0x800000);
  CHECK(space[267] == 0x11000003u && space[268] == 0xE458 && space[269] == 0x5004);
  // A set without one of the lists.
  OaMetricSet only_flex{ArrayView<const RegisterWrite>(), ArrayView<const RegisterWrite>(), ArrayView<const RegisterWrite>(flex)};
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(emit_metric_set(w2, only_flex) == MemStatus::Ok && w2.count() == 5);
  // Refusals: a register in the wrong list, an unaligned one, no room (nothing written).
  const RegisterWrite wrong[] = {{0x2710, 0}};
  OaMetricSet bad{ArrayView<const RegisterWrite>(wrong), ArrayView<const RegisterWrite>(), ArrayView<const RegisterWrite>()};
  CHECK(check_metric_set(bad) == MemStatus::BadArgument);
  const RegisterWrite odd[] = {{0x2712, 0}};
  bad = OaMetricSet{ArrayView<const RegisterWrite>(), ArrayView<const RegisterWrite>(odd), ArrayView<const RegisterWrite>()};
  CHECK(check_metric_set(bad) == MemStatus::BadArgument);
  const RegisterWrite gdt[] = {{0x9840, 0x80}};   // Gen11 enables the NOA network through RPM_CONFIG1, not GDT_CHICKEN_BITS
  bad = OaMetricSet{ArrayView<const RegisterWrite>(gdt), ArrayView<const RegisterWrite>(), ArrayView<const RegisterWrite>()};
  CHECK(check_metric_set(bad) == MemStatus::BadArgument);
  std::vector<uint32_t> small(270, 0);
  IntelMemCommandWriter s(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(emit_metric_set(s, set) == MemStatus::NoSpace && s.count() == 0 && small[0] == 0);
  std::vector<RegisterWrite> huge(4097, RegisterWrite{0x9888, 0});
  bad = OaMetricSet{ArrayView<const RegisterWrite>(huge.data(), huge.size()), ArrayView<const RegisterWrite>(), ArrayView<const RegisterWrite>()};
  CHECK(check_metric_set(bad) == MemStatus::BadArgument);
}

static void test_context() {
  std::vector<uint32_t> state(0x800, 0);
  OaContextValues values;
  values.context_control = 0x43;
  for (uint32_t n = 0; n < 7; ++n) values.flex[n] = 0x100 + n;
  ArrayView<uint32_t> view(state.data(), state.size());
  // An image the hardware never saved: the slots are empty.
  CHECK(write_context_slots(view, values) == MemStatus::Invalid && state[0x125] == 0);
  state[0x124] = 0x2360;
  const uint32_t flex[7] = {0xE458, 0xE558, 0xE658, 0xE758, 0xE45C, 0xE55C, 0xE65C};
  for (uint32_t n = 0; n < 7; ++n) state[0x78E + 2 * n] = flex[n];
  state[0x78E + 12] = 0;   // the last flex slot missing: nothing written
  CHECK(write_context_slots(view, values) == MemStatus::Invalid && state[0x125] == 0 && state[0x78F] == 0);
  state[0x78E + 12] = 0xE65C;
  CHECK(write_context_slots(view, values) == MemStatus::Ok);
  CHECK(state[0x125] == 0x43);
  for (uint32_t n = 0; n < 7; ++n) CHECK(state[0x78F + 2 * n] == 0x100 + n && state[0x78E + 2 * n] == flex[n]);
  // OACTXCONTROL saved relative to the render base.
  state[0x124] = 0x360;
  values.context_control = 0;
  CHECK(write_context_slots(view, values) == MemStatus::Ok && state[0x125] == 0);
  // A flex register saved relative is not a valid slot (it lies outside the engine block).
  state[0x78E] = 0xE458 - 0x2000;
  CHECK(write_context_slots(view, values) == MemStatus::Invalid);
  // Too short a view.
  CHECK(write_context_slots(ArrayView<uint32_t>(state.data(), 0x78E + 13), values) == MemStatus::BadArgument);

  uint32_t space[20] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  values.context_control = 0x43;
  CHECK(emit_context_values(w, values) == MemStatus::Ok && w.count() == 17);
  CHECK(space[0] == 0x1100000Fu && space[1] == 0x2360 && space[2] == 0x43 && space[3] == 0xE458 && space[4] == 0x100 && space[15] == 0xE65C &&
        space[16] == 0x106);
}

static void test_stream() {
  const IclDevice d = make();
  drivertest::FakeIntelIclGt gt(d.mem);
  auto& r = gt.regs();
  r.poke(kRpmConfig1, 0x1E);
  std::vector<uint8_t> memory(128u << 10, 0xAA);
  OaStreamConfig config;
  config.format = OaFormat::A12;   // 64-byte reports
  config.buffer = 0x400000;
  config.buffer_bytes = memory.size();
  config.memory = ArrayView<uint8_t>(memory.data(), memory.size());
  IntelIclOa oa(gt.rig.uncore);
  r.clear_log();
  CHECK(oa.enable(config) == MemStatus::Ok && oa.open());
  using W = drivertest::RegisterModel::Write;
  const std::vector<W> want = {{kRpmConfig1, 0x21E}, {0x2B08, 0}, {0x2B0C, 0x400000}, {0x23B4, 0}, {0x2B14, 0x400001}, {0x2B10, 0x400000},
                               {0x2B00, 0x1}};
  const std::vector<W> got = oa_writes(r);
  CHECK(got.size() == want.size());
  for (uint64_t i = 0; i < want.size() && i < got.size(); ++i) CHECK(got[i].offset == want[i].offset && got[i].value == want[i].value);
  bool cleared = true;
  for (uint8_t b : memory) cleared = cleared && b == 0;
  CHECK(cleared);
  CHECK(oa.enable(config) == MemStatus::Busy);

  // Three reports written, the tail after the third; the third has not landed yet (ID and timestamp zero).
  for (uint32_t i = 0; i < 2; ++i) {
    put32(memory, 64 * i, 0x10000 | i);   // report ID
    put32(memory, 64 * i + 4, 1000 + i);  // timestamp
    put32(memory, 64 * i + 16, 0x5000 + i);
  }
  r.poke(0x2B10, 0x400000 + 3 * 64);
  std::vector<uint32_t> seen;
  IntelIclOa::ReadResult res;
  r.clear_log();
  CHECK(oa.read([&](ArrayView<const uint8_t> rep) { seen.push_back(uint32_t{rep[16]} | (uint32_t{rep[17]} << 8)); }, &res) == MemStatus::Ok);
  CHECK(res.reports == 2 && !res.reports_lost && !res.overflow_recovered);
  CHECK(seen.size() == 2 && seen[0] == 0x5000 && seen[1] == 0x5001);
  CHECK(memory[0] == 0 && memory[4] == 0 && memory[64] == 0 && memory[68] == 0);   // ID and timestamp cleared
  CHECK(r.writes_to(0x2B0C).size() == 1 && r.writes_to(0x2B0C)[0] == 0x400000 + 128);
  // The third lands: the next read gets it alone.
  put32(memory, 128, 0x10002);
  put32(memory, 132, 1002);
  seen.clear();
  CHECK(oa.read([&](ArrayView<const uint8_t>) { seen.push_back(0); }, &res) == MemStatus::Ok && res.reports == 1);
  CHECK(r.writes_to(0x2B0C).back() == 0x400000 + 192);
  // Nothing new: no head write.
  r.clear_log();
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::Ok && res.reports == 0 && r.writes_to(0x2B0C).empty());

  // Wrap: the tail behind the head.
  const uint32_t last = static_cast<uint32_t>(memory.size()) - 64;
  // Move the head near the end by reading reports up to there.
  for (uint32_t at = 192; at < memory.size(); at += 64) {
    put32(memory, at, 0x10000);
    put32(memory, at + 4, 1);
  }
  r.poke(0x2B10, 0x400000 + last);
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::Ok && res.reports == (last - 192) / 64);
  put32(memory, 0, 0x10000);
  put32(memory, 4, 7);
  r.poke(0x2B10, 0x400000 + 64);   // the report at the end and the one at the start
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::Ok && res.reports == 2);
  CHECK(r.writes_to(0x2B0C).back() == 0x400000 + 64);

  // Report lost: OASTATUS rewritten with bits 0 and 2 cleared and the wrap bits set.
  r.poke(0x2B08, 0x5 | 0x8);
  r.clear_log();
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::Ok && res.reports_lost);
  CHECK(r.writes_to(0x2B08).size() == 1 && r.writes_to(0x2B08)[0] == (0x8u | (1u << 16) | (1u << 17)));
  // Overflow: disabled, the buffer initialised again, enabled.
  r.poke(0x2B08, 0x2);
  memory[300] = 0x55;
  r.clear_log();
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::Ok && res.overflow_recovered && res.reports == 0);
  const std::vector<W> again = oa_writes(r);
  const std::vector<W> want_again = {{0x2B00, 0}, {0x2B08, 0}, {0x2B0C, 0x400000}, {0x23B4, 0}, {0x2B14, 0x400001}, {0x2B10, 0x400000},
                                     {0x2B00, 0x1}};
  CHECK(again.size() == want_again.size());
  for (uint64_t i = 0; i < want_again.size() && i < again.size(); ++i) CHECK(again[i].offset == want_again[i].offset && again[i].value == want_again[i].value);
  CHECK(memory[300] == 0);
  r.poke(0x2B08, 0);
  // A tail outside the buffer.
  r.poke(0x2B10, 0x500000);
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::Invalid);
  r.poke(0x2B10, 0x400000);

  // Disable: OACONTROL 0, bit 0 polled, NOA off (the other RPM_CONFIG1 bits kept).
  r.clear_log();
  CHECK(oa.disable() == MemStatus::Ok && !oa.open());
  CHECK(r.writes_to(0x2B00).size() == 1 && r.writes_to(0x2B00)[0] == 0);
  CHECK(r.writes_to(kRpmConfig1).size() == 1 && r.writes_to(kRpmConfig1)[0] == 0x1E);
  CHECK(oa.disable() == MemStatus::NotReady);
  CHECK(oa.read([&](ArrayView<const uint8_t>) {}, &res) == MemStatus::NotReady);

  // A filtered stream: OACTXID before OACONTROL, bit 1 set; format 5.
  std::vector<uint8_t> big(16u << 20, 0);
  OaStreamConfig f = config;
  f.format = OaFormat::A32u40A4u32B8C8;
  f.buffer = 0x1000000;
  f.buffer_bytes = big.size();
  f.memory = ArrayView<uint8_t>(big.data(), big.size());
  f.context_filter = true;
  f.context_id = 0x1FFFFF;
  r.clear_log();
  CHECK(oa.enable(f) == MemStatus::Ok);
  CHECK(r.wrote_in_order({{0x2B14, 0x1000039}, {0x2364, 0x1FFFFF}, {0x2B00, (5u << 2) | 2u | 1u}}));
  // OACONTROL that never stops: Timeout after 50 ms, the NOA network still turned off.
  r.define(0x2B00).on_read([](uint64_t) -> uint64_t { return 1; });
  const uint64_t t0 = gt.rig.time.now_us();
  r.clear_log();
  CHECK(oa.disable() == MemStatus::Timeout);
  CHECK(gt.rig.time.now_us() - t0 >= IntelIclOa::kDisableTimeoutUs);
  CHECK(r.writes_to(kRpmConfig1).size() == 1 && (r.writes_to(kRpmConfig1)[0] & kRpmConfig1NoaEnable) == 0);
}

static void test_stream_failures() {
  const IclDevice d = make();
  std::vector<uint8_t> memory(128u << 10, 0);
  OaStreamConfig config;
  config.format = OaFormat::A12;
  config.buffer = 0x400000;
  config.buffer_bytes = memory.size();
  config.memory = ArrayView<uint8_t>(memory.data(), memory.size());
  {
    drivertest::FakeIntelIclGt gt(d.mem);
    IntelIclOa oa(gt.rig.uncore);
    OaStreamConfig bad = config;
    bad.format = static_cast<OaFormat>(3);
    CHECK(oa.enable(bad) == MemStatus::BadArgument);
    bad = config;
    bad.buffer = 0x410000;   // not aligned to 128 KiB
    CHECK(oa.enable(bad) == MemStatus::BadArgument);
    bad = config;
    bad.memory = ArrayView<uint8_t>(memory.data(), 4096);
    CHECK(oa.enable(bad) == MemStatus::BadArgument);
    CHECK(gt.regs().writes_to(0x2B00).empty() && gt.regs().writes_to(kRpmConfig1).empty() && !oa.open());
  }
  {
    // A dead device: nothing written.
    drivertest::FakeIntelIclGt gt(d.mem);
    gt.regs().poke(kRpmConfig1, 0xFFFFFFFF);
    IntelIclOa oa(gt.rig.uncore);
    CHECK(oa.enable(config) == MemStatus::Dead && !oa.open() && gt.regs().writes_to(0x2B00).empty());
  }
  {
    // The render well does not wake: NoWake, and the stream is not open.
    drivertest::FakeIntelIclGt gt(d.mem);
    gt.wedge(intel_mem::Domain::Render);
    IntelIclOa oa(gt.rig.uncore);
    CHECK(oa.enable(config) == MemStatus::NoWake && !oa.open());
  }
}

int main() {
  test_values();
  test_metric_set();
  test_context();
  test_stream();
  test_stream_failures();
  if (g_failed) {
    printf("IntelIclOaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclOaTest: all passed\n");
  return 0;
}
