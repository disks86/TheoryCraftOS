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

// The Haswell OA unit of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15 and the metric sets of its PerfCounters companion:
// the register ranges, the configuration as MI_LOAD_REGISTER_IMM on the render ring (run by a model that writes the registers), the
// enable sequence's register values, reading with the stable tail, skipped and wrapped reports, the head write-back, the overflow
// restart, the sticky report-lost bit, the disable and its time-out, a failing access or allocation at every point leaving nothing
// changed, and the equations of every counter of the six sets (RenderBasic's GpuTime over one second is 10^9 ns; checklist 21).
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Oa.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// The OA registers as section 15 describes them: plain storage, OACONTROL bit 0 reads back what was written unless `stuck_enable`
// (the unit does not stop). The access numbered `fail_at` fails.
struct Regs final : IIntelGen7Mmio {
  std::map<uint32_t, uint32_t> r;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  int64_t fail_at = -1;   // the access (0-based) that fails
  int64_t calls = 0;
  bool stuck_enable = false;
  bool dead = false;
  bool read32(uint32_t offset, uint32_t* value) override {
    if (calls++ == fail_at) return false;
    *value = dead ? 0xffffffffu : r[offset];
    if (offset == oa_reg::kControl && stuck_enable) *value |= 1u;
    return true;
  }
  bool write32(uint32_t offset, uint32_t value) override {
    if (calls++ == fail_at) return false;
    r[offset] = value;
    writes.push_back({offset, value});
    return true;
  }
};

struct Objects final : IIntelGen7GgttObjects {
  std::map<uint64_t, std::vector<uint8_t>> live;
  uint64_t next = 1;
  bool fail = false;
  uint32_t ggtt_base = 0x02000000u;
  std::vector<Gen7Usage> usages;
  MemStatus allocate(uint32_t bytes, Gen7Usage usage, Gen7GgttObject* out) override {
    if (fail) return MemStatus::OutOfMemory;
    const uint64_t h = next++;
    auto& m = live[h];
    m.assign((bytes + 4095u) & ~4095u, 0xcc);
    out->handle = h;
    out->ggtt = ggtt_base;
    out->cpu = ByteView(m.data(), m.size());
    usages.push_back(usage);
    return MemStatus::Ok;
  }
  void release(const Gen7GgttObject& o) override { live.erase(o.handle); }
};

// The render ring: executes MI_LOAD_REGISTER_IMM into the register model and checks every other dword is MI_NOOP.
struct Ring final : IIntelGen7RenderRing {
  Regs* regs = nullptr;
  MemStatus result = MemStatus::Ok;
  std::vector<uint32_t> ran;
  bool bad_command = false;
  MemStatus run(ArrayView<const uint32_t> commands) override {
    ran.assign(commands.begin(), commands.end());
    if (result != MemStatus::Ok) return result;
    if (ran.size() % 2 != 0) bad_command = true;
    for (size_t i = 0; i < ran.size();) {
      const uint32_t d = ran[i];
      if (d == 0) {
        ++i;
        continue;
      }
      if ((d & 0xffffff00u) != 0x11000000u) {
        bad_command = true;
        return MemStatus::Ok;
      }
      const uint32_t n = ((d & 0xffu) + 1) / 2;
      for (uint32_t k = 0; k < n; ++k) regs->r[ran[i + 1 + 2 * k]] = ran[i + 2 + 2 * k];
      i += 1 + 2 * n;
    }
    return MemStatus::Ok;
  }
};

struct Rig {
  Gen7Variant v;
  Regs regs;
  drivertest::FakeDriverTime time;
  Objects objects;
  Ring ring;
  IntelGen7Oa oa;
  explicit Rig(uint16_t device = 0x0416) : v(variant(device)), oa(v, regs, time, objects, ring) {
    ring.regs = &regs;
    regs.r[oa_reg::kMiscCpCtl] = 0x5u;
    regs.r[oa_reg::kUcgCtl1] = 0x100u;
  }
  std::vector<uint8_t>& buffer() { return objects.live.begin()->second; }
  void put_report(uint32_t offset, uint32_t id, uint32_t timestamp, uint32_t bytes = 256) {
    auto& b = buffer();
    for (uint32_t i = 0; i < bytes; ++i) b[offset + i] = static_cast<uint8_t>(i + 1);
    auto put = [&](uint32_t at, uint32_t v) { memcpy(&b[offset + at], &v, 4); };
    put(0, id);
    put(4, timestamp);
  }
  void set_tail(uint32_t offset, uint32_t extra = 0) { regs.r[oa_reg::kStatus1] = (objects.ggtt_base + offset) | (7u << 3) | extra; }
};

OaStreamConfig render_basic(uint8_t exponent = 5) {
  const oa::OaMetricSet* set = oa_find_set("RenderBasic");
  OaStreamConfig c;
  c.noa = oa_noa(*set);
  c.triggers = oa_triggers(*set);
  c.exponent = exponent;
  return c;
}

void test_ranges() {
  CHECK(oa_noa_address_allowed(0x9840) && oa_noa_address_allowed(0x9888) && !oa_noa_address_allowed(0x988c));
  CHECK(oa_noa_address_allowed(0x91b8) && oa_noa_address_allowed(0x91cc) && !oa_noa_address_allowed(0x91d0) && !oa_noa_address_allowed(0x91b4));
  CHECK(oa_noa_address_allowed(0xe180) && !oa_noa_address_allowed(0xe184));
  CHECK(oa_noa_address_allowed(0x9e80) && oa_noa_address_allowed(0x9ea4) && oa_noa_address_allowed(0x9ec0) && !oa_noa_address_allowed(0x9ec4));
  CHECK(oa_noa_address_allowed(0x25100) && oa_noa_address_allowed(0x2ff90) && !oa_noa_address_allowed(0x2ff94));
  CHECK(!oa_noa_address_allowed(0x9841));   // not dword aligned
  CHECK(oa_trigger_address_allowed(0x2710) && oa_trigger_address_allowed(0x272c) && !oa_trigger_address_allowed(0x2730));
  CHECK(oa_trigger_address_allowed(0x2740) && oa_trigger_address_allowed(0x275c) && oa_trigger_address_allowed(0x2770));
  CHECK(oa_trigger_address_allowed(0x27ac) && !oa_trigger_address_allowed(0x27b0) && !oa_trigger_address_allowed(0x2360));
  // Every generated set passes the check.
  CHECK(oa_metric_sets().size() == 6);
  for (const oa::OaMetricSet& set : oa_metric_sets()) CHECK(oa_check_config(oa_noa(set), oa_triggers(set)) == MemStatus::Ok);
  const oa::OaRegister bad[] = {{0x2360, 1}};
  CHECK(oa_check_config(ArrayView<const oa::OaRegister>(bad), {}) == MemStatus::BadArgument);
  CHECK(oa_check_config({}, ArrayView<const oa::OaRegister>(bad)) == MemStatus::BadArgument);
  CHECK(oa_report_bytes(OaFormat::A45B8C8) == 256 && oa_report_bytes(OaFormat::A13) == 64 && oa_report_bytes(OaFormat::A29) == 128);
  CHECK(oa_report_bytes(OaFormat::A13B8C8) == 128 && oa_report_bytes(OaFormat::B4C8) == 64 && oa_report_bytes(OaFormat::B4C8A16) == 128);
  CHECK(oa_report_bytes(OaFormat::C4B8) == 64 && oa_report_bytes(OaFormat::A29B8C8) == 0 && oa_report_bytes(static_cast<OaFormat>(9)) == 0);
  CHECK(oa_find_set("SamplerBalance") != nullptr && oa_find_set("Nope") == nullptr);
}

void test_emit() {
  // 130 registers: commands of 64, 64 and 2; then the trigger list.
  std::vector<oa::OaRegister> noa;
  for (uint32_t i = 0; i < 130; ++i) noa.push_back({0x25100u + 4 * i, i});
  const oa::OaRegister trig[] = {{0x2710, 7}};
  std::vector<uint32_t> space(400);
  hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(oa_emit_config(w, ArrayView<const oa::OaRegister>(noa.data(), noa.size()), ArrayView<const oa::OaRegister>(trig)) == MemStatus::Ok);
  CHECK(space[0] == (0x11000000u | 127u) && space[1] == 0x25100u && space[2] == 0);
  CHECK(space[129] == (0x11000000u | 127u) && space[130] == 0x25100u + 4 * 64);
  CHECK(space[258] == (0x11000000u | 3u) && space[263] == (0x11000000u | 1u) && space[264] == 0x2710u && space[265] == 7u);
  CHECK(w.count() == 266);   // 129 + 129 + 5 + 3, even: no padding
  // All or nothing.
  std::vector<uint32_t> small(265);
  hardware::intel_mem::IntelMemCommandWriter s(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(oa_emit_config(s, ArrayView<const oa::OaRegister>(noa.data(), noa.size()), ArrayView<const oa::OaRegister>(trig)) == MemStatus::NoSpace);
  CHECK(s.count() == 0);
  // An odd count is padded with MI_NOOP.
  std::vector<uint32_t> odd(8);
  hardware::intel_mem::IntelMemCommandWriter o(ArrayView<uint32_t>(odd.data(), odd.size()));
  CHECK(oa_emit_config(o, {}, ArrayView<const oa::OaRegister>(trig)) == MemStatus::Ok && o.count() == 4 && odd[3] == 0);
}

void test_enable_disable() {
  Rig r;
  CHECK(r.oa.enable(render_basic(5)) == MemStatus::Ok && r.oa.enabled());
  CHECK(r.objects.live.size() == 1 && r.objects.usages[0] == Gen7Usage::Shared);
  CHECK(r.buffer().size() == kOaBufferBytes && r.buffer()[0] == 0 && r.buffer()[kOaBufferBytes - 1] == 0);   // zeroed
  CHECK(r.regs.r[oa_reg::kMiscCpCtl] == 0x4u && r.regs.r[oa_reg::kUcgCtl1] == 0x180u);
  CHECK(!r.ring.bad_command && r.regs.r[0x9840] == 0x80u && r.regs.r[0x25440] == 0x00100000u && r.regs.r[0x2724] == 0x00800000u);
  const uint32_t base = r.objects.ggtt_base;
  CHECK(r.regs.r[oa_reg::kStatus2] == (base | 1u) && r.regs.r[oa_reg::kBuffer] == base && r.regs.r[oa_reg::kStatus1] == (base | (7u << 3)));
  CHECK(r.regs.r[oa_reg::kControl] == ((5u << 6) | (1u << 5) | (5u << 2) | 1u));
  // The order of steps 2, 4 and 5 (the ring ran between 2 and 4).
  std::vector<uint32_t> order;
  for (auto& [offset, value] : r.regs.writes) order.push_back(offset);
  CHECK((order == std::vector<uint32_t>{oa_reg::kMiscCpCtl, oa_reg::kUcgCtl1, oa_reg::kStatus2, oa_reg::kBuffer, oa_reg::kStatus1, oa_reg::kControl}));
  CHECK(r.oa.enable(render_basic()) == MemStatus::Busy);
  CHECK(r.oa.disable() == MemStatus::Ok && !r.oa.enabled() && r.objects.live.empty());
  CHECK(r.regs.r[oa_reg::kControl] == 0 && r.regs.r[oa_reg::kMiscCpCtl] == 0x5u && r.regs.r[oa_reg::kUcgCtl1] == 0x100u);
  CHECK(r.regs.r[0x9840] == 0);   // NOA off
  CHECK(r.oa.disable() == MemStatus::Ok);

  // Per-context mode, not periodic.
  OaStreamConfig c = render_basic();
  c.periodic = false;
  c.per_context = true;
  c.context_ggtt = 0x00345000;
  CHECK(r.oa.enable(c) == MemStatus::Ok);
  CHECK(r.regs.r[oa_reg::kControl] == (0x00345000u | (5u << 6) | (5u << 2) | 2u | 1u));
  CHECK(r.oa.disable() == MemStatus::Ok);
}

void test_enable_refusals() {
  {
    Rig r(0x0162);   // Ivy Bridge
    CHECK(r.oa.enable(render_basic()) == MemStatus::Unsupported);
    Rig b(0x0f31);   // Bay Trail
    CHECK(b.oa.enable(render_basic()) == MemStatus::Unsupported);
  }
  Rig r;
  OaStreamConfig c = render_basic(32);
  CHECK(r.oa.enable(c) == MemStatus::BadArgument);
  c.periodic = false;   // the exponent does not matter without the timer
  CHECK(r.oa.enable(c) == MemStatus::Ok && r.oa.disable() == MemStatus::Ok);
  const size_t touched = r.regs.writes.size();
  c = render_basic();
  c.format = OaFormat::A29B8C8;
  CHECK(r.oa.enable(c) == MemStatus::BadArgument);
  c = render_basic();
  c.per_context = true;
  c.context_ggtt = 0x1234;
  CHECK(r.oa.enable(c) == MemStatus::BadArgument);
  c.context_ggtt = 0;
  CHECK(r.oa.enable(c) == MemStatus::BadArgument);
  const oa::OaRegister bad[] = {{0x2360, 1}};
  c = render_basic();
  c.triggers = ArrayView<const oa::OaRegister>(bad);
  CHECK(r.oa.enable(c) == MemStatus::BadArgument);
  CHECK(r.regs.writes.size() == touched);   // the refusals touched no register
  r.objects.fail = true;
  CHECK(r.oa.enable(render_basic()) == MemStatus::OutOfMemory && !r.oa.enabled());
  r.objects.fail = false;
  r.objects.ggtt_base = 0xff800000u;   // 16 MiB would wrap 4 GiB
  CHECK(r.oa.enable(render_basic()) == MemStatus::BadArgument && r.objects.live.empty());
}

void test_failures_undo() {
  // Each register access of enable() fails in turn; the ring fails; all-ones: nothing stays enabled, allocated or changed.
  // Accesses: two reads, two gate writes, three pointer writes, OACONTROL.
  for (int64_t fail = 0; fail < 9; ++fail) {
    Rig r;
    r.regs.fail_at = fail;
    const MemStatus st = r.oa.enable(render_basic());
    if (fail >= 8) {
      CHECK(st == MemStatus::Ok);
      continue;
    }
    CHECK(st == MemStatus::NoWake && !r.oa.enabled() && r.objects.live.empty());
    CHECK(r.regs.r[oa_reg::kMiscCpCtl] == 0x5u && r.regs.r[oa_reg::kUcgCtl1] == 0x100u);
    CHECK(r.regs.r[oa_reg::kControl] == 0);
  }
  Rig ring;
  ring.ring.result = MemStatus::Timeout;
  CHECK(ring.oa.enable(render_basic()) == MemStatus::Timeout && ring.objects.live.empty());
  CHECK(ring.regs.r[oa_reg::kMiscCpCtl] == 0x5u && ring.regs.r[oa_reg::kUcgCtl1] == 0x100u);
  Rig dead;
  dead.regs.dead = true;
  CHECK(dead.oa.enable(render_basic()) == MemStatus::Dead && dead.objects.live.empty());
}

void test_read() {
  Rig r;
  CHECK(r.oa.enable(render_basic()) == MemStatus::Ok);
  std::vector<uint8_t> out(4 * 256);
  OaReadResult res;
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 0);
  // Three reports, one of them never written (first dword 0).
  r.put_report(0, 0x11, 100);
  r.put_report(512, 0x13, 300);
  r.set_tail(768);
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 0);   // tail not yet stable
  r.time.advance(99);
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 0);
  r.time.advance(1);
  const size_t writes_before = r.regs.writes.size();
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 2 && res.skipped == 1);
  CHECK(out[0] == 0x11 && out[256] == 0x13 && out[256 + 8] == 9);
  CHECK(r.buffer()[0] == 0 && r.buffer()[4] == 0 && r.buffer()[8] == 9 && r.buffer()[512] == 0);   // headers zeroed, the rest kept
  CHECK(r.oa.head() == 768 && r.regs.writes.size() == writes_before + 1);
  CHECK(r.regs.r[oa_reg::kStatus2] == ((r.objects.ggtt_base + 768) | 1u));
  // Nothing new: no head write.
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 0 && r.regs.writes.size() == writes_before + 1);

  // A small output: one report now, the next one at the next read.
  r.put_report(768, 0x21, 400);
  r.put_report(1024, 0x22, 500);
  r.set_tail(1280);
  r.time.advance(200);
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 0);   // first sight of the new tail
  r.time.advance(200);
  CHECK(r.oa.read(ByteView(out.data(), 300), &res) == MemStatus::Ok && res.reports == 1 && out[0] == 0x21 && r.oa.head() == 1024);
  CHECK(r.oa.read(ByteView(out.data(), 300), &res) == MemStatus::Ok && res.reports == 1 && out[0] == 0x22 && r.oa.head() == 1280);

  // Wrapping at 16 MiB.
  Rig w;
  CHECK(w.oa.enable(render_basic()) == MemStatus::Ok);
  // Move the head to the last report by consuming empty reports... directly: reports at the end and at the start.
  w.set_tail(kOaBufferBytes - 256);
  CHECK(w.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok);
  w.time.advance(100);
  CHECK(w.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.skipped == (kOaBufferBytes - 256) / 256);
  CHECK(w.oa.head() == kOaBufferBytes - 256);
  w.put_report(kOaBufferBytes - 256, 0x31, 1);
  w.put_report(0, 0x32, 2);
  w.set_tail(256);
  CHECK(w.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok);
  w.time.advance(100);
  CHECK(w.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.reports == 2 && out[0] == 0x31 && out[256] == 0x32);
  CHECK(w.oa.head() == 256 && w.regs.r[oa_reg::kStatus2] == ((w.objects.ggtt_base + 256) | 1u));

  // A tail outside the buffer.
  w.regs.r[oa_reg::kStatus1] = (w.objects.ggtt_base - 64) | (7u << 3);
  CHECK(w.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Invalid);
  w.regs.r[oa_reg::kStatus1] = (w.objects.ggtt_base + kOaBufferBytes) | (7u << 3);
  CHECK(w.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Invalid);
  // Not open.
  Rig closed;
  CHECK(closed.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::NotReady);
}

void test_status_bits() {
  Rig r;
  CHECK(r.oa.enable(render_basic()) == MemStatus::Ok);
  std::vector<uint8_t> out(1024);
  OaReadResult res;
  // Report lost: reported once until the next enable.
  r.set_tail(0, oa_reg::kStatus1Lost);
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.report_lost);
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && !res.report_lost);
  // Buffer overflow: disabled, pointers rewritten, enabled again; the buffer is zeroed again.
  r.put_report(256, 0x77, 1);
  r.set_tail(512, oa_reg::kStatus1BufferOverflow);
  r.regs.writes.clear();
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.buffer_overflow && res.reports == 0);
  CHECK(r.oa.restarts() == 1 && r.oa.head() == 0 && r.buffer()[256] == 0);
  std::vector<uint32_t> order;
  for (auto& [offset, value] : r.regs.writes) order.push_back(offset);
  CHECK((order == std::vector<uint32_t>{oa_reg::kControl, oa_reg::kStatus2, oa_reg::kBuffer, oa_reg::kStatus1, oa_reg::kControl}));
  CHECK(r.regs.writes[0].second == 0 && (r.regs.writes[4].second & 1u) == 1u);
  // After the restart a report-lost bit is new again.
  r.set_tail(0, oa_reg::kStatus1Lost | oa_reg::kStatus1CounterOverflow);
  CHECK(r.oa.read(ByteView(out.data(), out.size()), &res) == MemStatus::Ok && res.report_lost && res.counter_overflow);
}

void test_disable_timeout() {
  Rig r;
  CHECK(r.oa.enable(render_basic()) == MemStatus::Ok);
  r.regs.stuck_enable = true;
  const uint64_t start = r.time.now_us();
  CHECK(r.oa.disable() == MemStatus::Timeout && r.oa.enabled() && r.objects.live.size() == 1);
  CHECK(r.time.now_us() - start >= kOaDisableTimeoutUs && r.time.now_us() - start < kOaDisableTimeoutUs + 100);
  CHECK(r.regs.r[oa_reg::kMiscCpCtl] == 0x4u);   // gates stay open while the unit runs
  r.regs.stuck_enable = false;
  CHECK(r.oa.disable() == MemStatus::Ok && r.objects.live.empty());
}

// Builds an A45_B8_C8 report.
std::vector<uint8_t> report(uint32_t timestamp, uint32_t a_base, uint32_t bc_base) {
  std::vector<uint8_t> b(256);
  auto put = [&](uint32_t dword, uint32_t v) { memcpy(&b[dword * 4], &v, 4); };
  put(0, 1);
  put(1, timestamp);
  for (uint32_t i = 0; i < 45; ++i) put(3 + i, a_base + i);
  for (uint32_t i = 0; i < 16; ++i) put(48 + i, bc_base + 10 * i);
  return b;
}

void test_accumulate_and_equations() {
  // Wrapping counters: earlier near 2^32, later past it.
  auto e = report(0xfff00000u, 0xffffff00u, 0xfffffff0u);
  auto l = report(0xfff00000u + 12'500'000u, 0x00000100u, 0x00000010u);
  OaAccumulator sums;
  CHECK(oa_accumulate(sums, ConstByteView(e.data(), e.size()), ConstByteView(l.data(), l.size())) == MemStatus::Ok);
  CHECK(sums.gpu_time == 12'500'000u && sums.a[0] == 0x200u && sums.a[44] == 0x200u && sums.b[0] == 0x20u && sums.c[7] == 0x20u);
  CHECK(oa_accumulate(sums, ConstByteView(e.data(), 255), ConstByteView(l.data(), l.size())) == MemStatus::BadArgument);

  const Gen7Variant v = variant(0x0416);   // Haswell GT2: 20 EUs, 1 slice, 2 subslices
  const OaVariables vars = oa_variables(v, 200, 1200, false);
  CHECK(vars.eu_count == 20 && vars.subslice_count == 2 && vars.subslice_mask == 3 && vars.max_hz == 1'200'000'000u && vars.timestamp_hz == 12'500'000u);
  const oa::OaMetricSet& rb = *oa_find_set("RenderBasic");
  // Checklist 21: one second of timestamps is 10^9 ns of GpuTime; GpuCoreClocks / GpuTime gives the frequency.
  OaAccumulator one;
  one.gpu_time = 12'500'000;
  one.c[2] = 650'000'000;   // RenderBasic's clock counter is C2
  one.a[41] = 325'000'000;
  one.a[0] = 20u * 65'000'000u;
  OaValue value;
  bool available = false;
  const oa::OaCounter* gpu_time = nullptr;
  const oa::OaCounter* freq = nullptr;
  const oa::OaCounter* busy = nullptr;
  const oa::OaCounter* eu_active = nullptr;
  const oa::OaCounter* eu_idle = nullptr;
  for (const oa::OaCounter& c : oa_counters(rb)) {
    if (!strcmp(c.symbol, "GpuTime")) gpu_time = &c;
    if (!strcmp(c.symbol, "AvgGpuCoreFrequency")) freq = &c;
    if (!strcmp(c.symbol, "GpuBusy")) busy = &c;
    if (!strcmp(c.symbol, "EuActive")) eu_active = &c;
    if (!strcmp(c.symbol, "EuIdle")) eu_idle = &c;
  }
  CHECK(gpu_time && freq && busy && eu_active);
  CHECK(oa_counter_value(rb, *gpu_time, one, vars, &value, &available) == OaEvalError::None && available && !value.is_float && value.u == 1'000'000'000u);
  CHECK(oa_counter_value(rb, *freq, one, vars, &value, &available) == OaEvalError::None && value.u == 650'000'000u);
  CHECK(oa_evaluate(rb, freq->max, one, vars, &value) == OaEvalError::None && value.u == 1'200'000'000u);
  CHECK(oa_counter_value(rb, *busy, one, vars, &value, &available) == OaEvalError::None && value.is_float && value.f > 49.99 && value.f < 50.01);
  CHECK(oa_counter_value(rb, *eu_active, one, vars, &value, &available) == OaEvalError::None && value.f > 9.99 && value.f < 10.01);
  if (eu_idle) {
    // 100 - (EuActive + EuStall), EuStall = A1 / EUs x 100 / clocks = 0.
    CHECK(oa_counter_value(rb, *eu_idle, one, vars, &value, &available) == OaEvalError::None && value.f > 89.99 && value.f < 90.01);
  }
  // Division by zero gives 0.
  OaAccumulator zero;
  CHECK(oa_counter_value(rb, *busy, zero, vars, &value, &available) == OaEvalError::None && value.f == 0.0);
  CHECK(oa_counter_value(rb, *freq, zero, vars, &value, &available) == OaEvalError::None && value.u == 0);

  // Availability: a subslice-1 counter on a GT1 part is missing; QueryMode counters only in query mode.
  const oa::OaMetricSet& sb = *oa_find_set("SamplerBalance");
  const OaVariables gt1 = oa_variables(variant(0x0406), 200, 1000, false);
  for (const oa::OaCounter& c : oa_counters(sb)) {
    if (!strcmp(c.symbol, "Sampler1L2CacheMisses") || !strcmp(c.symbol, "Sampler1Bottleneck")) {
      CHECK(oa_counter_value(sb, c, zero, gt1, &value, &available) == OaEvalError::None && !available);
      CHECK(oa_counter_value(sb, c, zero, vars, &value, &available) == OaEvalError::None && available);
    }
  }
  bool saw_query = false;
  for (const oa::OaMetricSet& set : oa_metric_sets()) {
    for (const oa::OaCounter& c : oa_counters(set)) {
      if (strstr(c.availability, "$QueryMode")) {
        saw_query = true;
        CHECK(oa_counter_value(set, c, zero, vars, &value, &available) == OaEvalError::None && !available);
        OaVariables q = vars;
        q.query_mode = true;
        OaAccumulator p;
        p.perfcnt[0] = 77;
        p.perfcnt[1] = 55;
        CHECK(oa_counter_value(set, c, p, q, &value, &available) == OaEvalError::None && available && (value.u == 77 || value.u == 55 || value.u > 0));
      }
    }
  }
  CHECK(saw_query);

  // Every equation, maximum and availability of the six sets evaluates on varied sums.
  OaAccumulator varied;
  varied.gpu_time = 1'000'000;
  for (uint32_t i = 0; i < 45; ++i) varied.a[i] = 1000 + 37 * i;
  for (uint32_t i = 0; i < 8; ++i) varied.b[i] = 5000 + 11 * i, varied.c[i] = 7000 + 13 * i;
  uint32_t evaluated = 0;
  for (const oa::OaMetricSet& set : oa_metric_sets()) {
    for (const oa::OaCounter& c : oa_counters(set)) {
      CHECK(oa_counter_value(set, c, varied, vars, &value, &available) == OaEvalError::None);
      if (c.max[0]) CHECK(oa_evaluate(set, c.max, varied, vars, &value) == OaEvalError::None);
      ++evaluated;
    }
  }
  CHECK(evaluated == 70 + 52 + 22 + 56 + 56 + 57);

  // Malformed equations.
  CHECK(oa_evaluate(rb, "UADD", one, vars, &value) == OaEvalError::StackUnderflow);
  CHECK(oa_evaluate(rb, "1 2", one, vars, &value) == OaEvalError::LeftOver);
  CHECK(oa_evaluate(rb, "", one, vars, &value) == OaEvalError::StackUnderflow);
  CHECK(oa_evaluate(rb, "A 45 READ", one, vars, &value) == OaEvalError::BadRead);
  CHECK(oa_evaluate(rb, "B 8 READ", one, vars, &value) == OaEvalError::BadRead);
  CHECK(oa_evaluate(rb, "1 2 READ", one, vars, &value) == OaEvalError::BadRead);
  CHECK(oa_evaluate(rb, "A 1 UADD", one, vars, &value) == OaEvalError::Syntax);
  CHECK(oa_evaluate(rb, "$Nope", one, vars, &value) == OaEvalError::UnknownName);
  CHECK(oa_evaluate(rb, "1 2 FOO", one, vars, &value) == OaEvalError::Syntax);
  CHECK(oa_evaluate(rb, "0x1g", one, vars, &value) == OaEvalError::Syntax);
  CHECK(oa_evaluate(rb, "99999999999999999999", one, vars, &value) == OaEvalError::Syntax);
  CHECK(oa_evaluate(rb, "0x10 2 << 3 >> 5 UMIN 1 USUB", one, vars, &value) == OaEvalError::None && value.u == 4);
  CHECK(oa_evaluate(rb, "3 2 UGT 2 2 UGTE AND 1 2 ULT AND 3 3 ULTE AND", one, vars, &value) == OaEvalError::None && value.u == 1);
  CHECK(oa_evaluate(rb, "1 3 FDIV 2 FMUL 0 FMAX", one, vars, &value) == OaEvalError::None && value.is_float && value.f > 0.66 && value.f < 0.67);
  std::string deep;
  for (int i = 0; i < 40; ++i) deep += "1 ";
  CHECK(oa_evaluate(rb, deep.c_str(), one, vars, &value) == OaEvalError::StackOverflow);
  // Bit flips and truncations of every real equation never crash (they may fail).
  for (const oa::OaMetricSet& set : oa_metric_sets()) {
    for (const oa::OaCounter& c : oa_counters(set)) {
      std::string text = c.equation;
      for (size_t cut = 0; cut < text.size(); cut += 3) {
        std::string t = text.substr(0, cut);
        (void)oa_evaluate(set, t.c_str(), varied, vars, &value);
      }
      for (size_t at = 0; at < text.size(); at += 5) {
        std::string t = text;
        t[at] = static_cast<char>(t[at] ^ 0x08);
        if (t[at] == 0) continue;
        (void)oa_evaluate(set, t.c_str(), varied, vars, &value);
      }
    }
  }
}

}  // namespace

int main() {
  test_ranges();
  test_emit();
  test_enable_disable();
  test_enable_refusals();
  test_failures_undo();
  test_read();
  test_status_bits();
  test_disable_timeout();
  test_accumulate_and_equations();
  if (g_failed) {
    printf("IntelGen7OaTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelGen7OaTest: passed\n");
  return 0;
}
