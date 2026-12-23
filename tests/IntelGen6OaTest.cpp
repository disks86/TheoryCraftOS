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

// The OA counters of Gen6SandyBridge.md 15.8 against tests/FakeIntelGen6Gt.hpp: the programming order (RC6 off by the PRM's recipe, EU
// clock gating off, OASTATUS2 / OABUFFER / OASTATUS1, OACONTROL last), the buffer move sequence, the status bits, forcewake held while
// counting, restore on disable and on failure, refused configurations, MI_REPORT_PERF_COUNT, and the report decoder with truncated,
// oversized and bit-flipped reports.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Gt;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IntelMemDevice snb() { return identify(0x8086, 0x0126, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

constexpr uint32_t kRcControl = 0xA090, kRcState = 0xA094, kUcgctl1 = 0x9400;
constexpr uint32_t kOacontrol = 0x2360, kOastatus1 = 0x2364, kOastatus2 = 0x2368, kOabuffer = 0x23B0;

struct Rig {
  explicit Rig(FakeIntelGen6Gt::Mode mode = FakeIntelGen6Gt::Mode::Follow) : gt(mode), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()) {
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start();
    gt.regs.poke(kRcControl, 0x88040000);   // RC6 on as IntelMemRc6 leaves it
    gt.regs.poke(kRcState, 0x00040000);
    gt.regs.poke(kUcgctl1, 0x000001A0);
    gt.regs.clear_log();
  }
  // The writes outside forcewake traffic.
  std::vector<drivertest::RegisterModel::Write> writes() {
    std::vector<drivertest::RegisterModel::Write> out;
    for (const auto& w : gt.regs.writes())
      if (w.offset != FakeIntelGen6Gt::kForcewake) out.push_back(w);
    return out;
  }
  FakeIntelGen6Gt gt;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  bool started = false;
};

bool same_writes(const std::vector<drivertest::RegisterModel::Write>& got, const std::vector<drivertest::RegisterModel::Write>& want) {
  bool same = got.size() == want.size();
  for (size_t i = 0; i < want.size() && i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) {
      printf("  write %zu: got %#llx=%#llx want %#llx=%#llx\n", i, (unsigned long long)got[i].offset, (unsigned long long)got[i].value,
             (unsigned long long)want[i].offset, (unsigned long long)want[i].value);
      same = false;
    }
  }
  return same;
}

OaConfig full_config() {
  OaConfig c;
  c.buffer = 0x00080000;          // 512 KiB aligned
  c.buffer_bytes = 64 * 1024;     // size code 3
  c.timer = true;
  c.timer_exponent = 10;
  c.filter_context = true;
  c.context_image = 0x0123F000;
  c.triggers.report_trigger1 = 0x11;
  c.triggers.report_trigger2 = 0x22;
  c.triggers.start_trigger1 = 0x33;
  c.triggers.start_trigger2 = 0x44;
  for (uint32_t i = 0; i < 8; ++i) c.triggers.cec[i] = 0x100 + i;
  return c;
}

void test_enable_order() {
  Rig r;
  CHECK(r.started);
  IntelGen6Oa oa(r.uncore);
  CHECK(oa.enable(full_config()) == MemStatus::Ok && oa.counting());
  const uint32_t control = 1u | (1u << 2) | (1u << 5) | (10u << 6) | (1u << 1) | 0x0123F000u;
  const std::vector<drivertest::RegisterModel::Write> want = {
      {kRcState, 0},          {kRcControl, 0x80000000}, {kUcgctl1, 0x000101A0}, {kOacontrol, 0},
      {0x237C, 0x11},         {0x2378, 0x22},           {0x238C, 0x33},         {0x2388, 0x44},
      {0x2390, 0x100},        {0x2394, 0x101},          {0x2398, 0x102},        {0x239C, 0x103},
      {0x23A0, 0x104},        {0x23A4, 0x105},          {0x23A8, 0x106},        {0x23AC, 0x107},
      {kOastatus2, 0x00080001}, {kOabuffer, 0x00080000}, {kOastatus1, 0x00080000u | (3u << 3)},
      {kOacontrol, control},
  };
  CHECK(same_writes(r.writes(), want));
  CHECK(r.fw.users(Domain::Render) == 1);   // held while counting
  CHECK(oa.enable(full_config()) == MemStatus::Busy);

  r.gt.regs.clear_log();
  CHECK(oa.disable() == MemStatus::Ok && !oa.counting());
  const std::vector<drivertest::RegisterModel::Write> restore = {
      {kOacontrol, 0}, {kUcgctl1, 0x000001A0}, {kRcControl, 0x88040000}, {kRcState, 0x00040000}};
  CHECK(same_writes(r.writes(), restore));
  CHECK(r.fw.users(Domain::Render) == 0);
  CHECK(oa.disable() == MemStatus::NotReady);
}

void test_snapshot_only() {
  // No buffer: the buffer registers are not written, no timer; the edge trigger needs a buffer.
  Rig r;
  IntelGen6Oa oa(r.uncore);
  OaConfig c;
  CHECK(oa.enable(c) == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(kOabuffer).empty() && r.gt.regs.writes_to(kOastatus1).empty());
  CHECK(r.gt.regs.writes_to(kOacontrol).back() == 0x5u);
  std::vector<uint32_t> space(8, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(oa.emit_snapshot(w, 0x00100040, 7) == MemStatus::Ok);
  CHECK(w.count() == 3 && space[0] == 0x14000001u && space[1] == 0x00100041u && space[2] == 7u);
  CHECK(oa.emit_snapshot(w, 0x00100020, 7) == MemStatus::BadArgument && w.count() == 3);   // 64-byte alignment
  CHECK(oa.emit_snapshot(w, uint64_t{1} << 32, 7) == MemStatus::BadArgument);
  CHECK(oa.consume(0x40) == MemStatus::NotReady);   // no buffer
  CHECK(oa.disable() == MemStatus::Ok);
  CHECK(oa.emit_snapshot(w, 0x00100040, 7) == MemStatus::NotReady);
}

void test_bad_configs() {
  Rig r;
  IntelGen6Oa oa(r.uncore);
  auto refused = [&](const OaConfig& c) {
    r.gt.regs.clear_log();
    return oa.enable(c) == MemStatus::BadArgument && r.writes().empty() && !oa.counting();
  };
  OaConfig c = full_config();
  c.buffer = 0x00040000;            // 256 KiB: not 512 KiB aligned
  CHECK(refused(c));
  c = full_config();
  c.buffer_bytes = 20 * 1024;       // not a multiple of 16 KiB
  CHECK(refused(c));
  c.buffer_bytes = 144 * 1024;      // above 128 KiB
  CHECK(refused(c));
  c.buffer_bytes = 0;               // a buffer address without a size
  CHECK(refused(c));
  c = full_config();
  c.buffer = uint64_t{1} << 32;
  CHECK(refused(c));
  c = OaConfig{};
  c.timer = true;                   // timer without a buffer
  CHECK(refused(c));
  c = full_config();
  c.timer_exponent = 64;
  CHECK(refused(c));
  c = full_config();
  c.timer = false;                  // an exponent without the timer
  CHECK(refused(c));
  c = full_config();
  c.context_image = 0x0123F800;     // not page aligned
  CHECK(refused(c));
  c = full_config();
  c.filter_context = false;         // a context without the filter
  CHECK(refused(c));
  c = OaConfig{};
  c.edge_trigger = true;
  CHECK(refused(c));
}

void test_failure_restores() {
  // OACONTROL does not hold its value: Invalid, and the RC6 and clock-gating registers are put back, forcewake let go.
  Rig r;
  r.gt.stuck_low(kOacontrol, 1u);
  IntelGen6Oa oa(r.uncore);
  CHECK(oa.enable(full_config()) == MemStatus::Invalid && !oa.counting());
  CHECK(r.gt.regs.peek(kRcControl) == 0x88040000u && r.gt.regs.peek(kRcState) == 0x00040000u && r.gt.regs.peek(kUcgctl1) == 0x1A0u);
  CHECK(r.fw.users(Domain::Render) == 0);

  // A well that never wakes: nothing is touched.
  Rig n(FakeIntelGen6Gt::Mode::Never);
  IntelGen6Oa oa2(n.uncore);
  CHECK(oa2.enable(full_config()) == MemStatus::NoWake);
  CHECK(n.gt.regs.writes_to(kOacontrol).empty() && n.gt.regs.writes_to(kRcControl).empty());

  // A device that reads all-ones.
  Rig d;
  d.gt.regs.poke(kRcControl, 0xFFFFFFFF);
  d.gt.regs.poke(kUcgctl1, 0xFFFFFFFF);
  IntelGen6Oa oa3(d.uncore);
  CHECK(oa3.enable(full_config()) == MemStatus::Dead && d.gt.regs.writes_to(kOacontrol).empty());
  CHECK(d.fw.users(Domain::Render) == 0);
}

void test_buffer_and_status() {
  Rig r;
  IntelGen6Oa oa(r.uncore);
  CHECK(oa.enable(full_config()) == MemStatus::Ok);
  const uint32_t control = static_cast<uint32_t>(r.gt.regs.peek(kOacontrol));
  r.gt.regs.clear_log();
  CHECK(oa.move_buffer(0x00100000, 128 * 1024) == MemStatus::Ok);
  const std::vector<drivertest::RegisterModel::Write> want = {
      {kOacontrol, control & ~1u}, {kOastatus2, 0x00100001}, {kOabuffer, 0x00100000}, {kOastatus1, 0x00100000u | (7u << 3)}, {kOacontrol, control}};
  CHECK(same_writes(r.writes(), want));
  CHECK(oa.config().buffer == 0x00100000 && oa.config().buffer_bytes == 128 * 1024);
  CHECK(oa.move_buffer(0x00100000, 0) == MemStatus::BadArgument);

  // The hardware moved the tail and flagged an overflow.
  r.gt.regs.poke(kOastatus1, 0x00100800u | (7u << 3) | 0x6u);
  r.gt.regs.poke(kOastatus2, 0x00100001u);
  OaStatus s;
  CHECK(oa.status(&s) == MemStatus::Ok);
  CHECK(s.tail == 0x00100800u && s.head == 0x00100000u && !s.report_lost && s.buffer_overflow && s.counter_overflow);
  CHECK(oa.clear_status() == MemStatus::Ok);
  CHECK(r.gt.regs.peek(kOastatus1) == (0x00100800u | (7u << 3)));
  r.gt.regs.clear_log();
  CHECK(oa.clear_status() == MemStatus::Ok && r.writes().empty());   // nothing set: nothing written
  CHECK(oa.consume(0x00100800) == MemStatus::Ok && r.gt.regs.peek(kOastatus2) == 0x00100801u);
  CHECK(oa.consume(0x00100810) == MemStatus::BadArgument);           // not 64-byte aligned
  CHECK(oa.consume(0x00120000) == MemStatus::BadArgument);           // past the buffer
  CHECK(oa.consume(0x000FFFC0) == MemStatus::BadArgument);           // before it

  CHECK(!oa.lost());
  r.gt.regs.poke(kOacontrol, 0);   // a reset cleared the unit
  CHECK(oa.lost());
  CHECK(oa.disable() == MemStatus::Ok && !oa.lost());
}

std::vector<uint8_t> report_bytes(const uint32_t* dwords) {
  std::vector<uint8_t> out(128);
  for (uint32_t i = 0; i < 32; ++i)
    for (uint32_t b = 0; b < 4; ++b) out[4 * i + b] = static_cast<uint8_t>(dwords[i] >> (8 * b));
  return out;
}

void test_reports() {
  uint32_t d[32];
  for (uint32_t i = 0; i < 32; ++i) d[i] = 0x1000u * i + i;
  std::vector<uint8_t> bytes = report_bytes(d);
  Optional<OaReport> rep = decode_oa_report(ConstByteView(bytes.data(), bytes.size()));
  CHECK(rep.has_value());
  if (rep.has_value()) {
    CHECK(rep->report_id == d[0] && rep->timestamp == d[1] && rep->reserved == d[2]);
    CHECK(rep->counters[0] == d[7] && rep->counters[1] == d[6] && rep->counters[4] == d[3]);
    CHECK(rep->counters[5] == d[15] && rep->counters[12] == d[8]);
    CHECK(rep->counters[13] == d[23] && rep->counters[20] == d[16]);
    CHECK(rep->counters[21] == d[31] && rep->counters[28] == d[24]);
  }
  // Every dword from 3 to 31 is exactly one counter.
  bool seen[32] = {};
  for (uint32_t c = 0; c < oa::kCounters; ++c) {
    const uint32_t at = oa_counter_dword(c);
    CHECK(at >= 3 && at < 32 && !seen[at]);
    seen[at] = true;
  }
  // Truncated, empty and oversized views are refused.
  CHECK(!decode_oa_report(ConstByteView(bytes.data(), 127)).has_value());
  CHECK(!decode_oa_report(ConstByteView()).has_value());
  std::vector<uint8_t> big(bytes);
  big.push_back(0);
  CHECK(!decode_oa_report(ConstByteView(big.data(), big.size())).has_value());
  // A flipped bit changes exactly the counter of its dword.
  for (uint32_t bit = 0; bit < 128 * 8; bit += 37) {
    std::vector<uint8_t> flipped(bytes);
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Optional<OaReport> f = decode_oa_report(ConstByteView(flipped.data(), flipped.size()));
    CHECK(f.has_value() && rep.has_value());
    if (!f.has_value() || !rep.has_value()) continue;
    const uint32_t dword = bit / 32;
    uint32_t changed = 0;
    for (uint32_t c = 0; c < oa::kCounters; ++c) changed += f->counters[c] != rep->counters[c];
    changed += (f->report_id != rep->report_id) + (f->timestamp != rep->timestamp) + (f->reserved != rep->reserved);
    CHECK(changed == 1);
    if (dword >= 3) {
      uint32_t counter = 0;
      while (oa_counter_dword(counter) != dword) ++counter;
      CHECK((f->counters[counter] ^ rep->counters[counter]) == 1u << (bit % 32));
    }
  }
  // Deltas wrap at 32 bits.
  OaReport a, b;
  a.timestamp = 0xFFFFFFF0u;
  b.timestamp = 0x10u;
  a.counters[26] = 0xFFFFFFFFu;
  b.counters[26] = 4;
  b.report_id = 9;
  const OaReport delta = oa_delta(a, b);
  CHECK(delta.timestamp == 0x20u && delta.counters[26] == 5u && delta.report_id == 9);

  std::vector<uint32_t> space(2, 0);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(emit_report_perf_count(w, 0x1000, 1) == MemStatus::NoSpace && w.count() == 0);
}

}  // namespace

int main() {
  test_enable_order();
  test_snapshot_only();
  test_bad_configs();
  test_failure_restores();
  test_buffer_and_status();
  test_reports();
  if (g_failed) {
    printf("IntelGen6OaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6OaTest: all passed\n");
  return 0;
}
