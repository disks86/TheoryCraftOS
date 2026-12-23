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

// The OA unit of docs/Hardware/Intel/Gen12XeLP.md section 13.5 against a model of its registers written from that section: OA_TLB_INV_CR
// clears itself after a write of 1, OAG_OACONTROL reads back what was written (bit 0 can be held stuck), the others are storage.
// Expected values are worked out by hand from 13.5.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpOa.hpp"

using namespace hardware::intel_xelp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::RegisterWrite;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

constexpr uint32_t kBuffer = 0x01000000;   // 16 MiB

struct OaModel {
  RegisterModel regs{"oa", 4u << 20};
  FakeDriverTime time;
  bool stuck_enable = false;
  OaModel() {
    regs.define(reg::oa::kOaTlbInvCr).self_clearing(1, 2);
    regs.define(reg::oa::kOagOacontrol).on_read([this](uint64_t v) { return stuck_enable ? (v | 1) : v; });
    regs.define(reg::oa::kSqcnt1).reset_value(0x00000003);
    regs.define(reg::oa::kRpmConfig1).reset_value((1u << 9) | 0x10);
  }
};

void test_allow_list() {
  CHECK(oa_metric_register_allowed(0xd00));
  CHECK(oa_metric_register_allowed(0xd04));
  CHECK(!oa_metric_register_allowed(0xd08));   // between multiplexer and NOA configuration
  CHECK(oa_metric_register_allowed(0xd0c));
  CHECK(oa_metric_register_allowed(0xd2c));
  CHECK(!oa_metric_register_allowed(0xd30));
  CHECK(oa_metric_register_allowed(0x9840));
  CHECK(oa_metric_register_allowed(0x9884));
  CHECK(oa_metric_register_allowed(0x9888));
  CHECK(!oa_metric_register_allowed(0x988c));
  CHECK(oa_metric_register_allowed(0x20cc));
  CHECK(oa_metric_register_allowed(0x2b2c));
  CHECK(!oa_metric_register_allowed(0x2b28));   // OAGLBCTXCTRL is the kernel's
  CHECK(oa_metric_register_allowed(0xd97c));
  CHECK(oa_metric_register_allowed(0xdc44));
  CHECK(!oa_metric_register_allowed(0xdc48));
  CHECK(oa_metric_register_allowed(0xe65c));
  CHECK(!oa_metric_register_allowed(0xe75c));   // not listed (only e758)
  CHECK(!oa_metric_register_allowed(0xd02));    // misaligned
  CHECK(!oa_metric_register_allowed(0xdaf4));   // OACONTROL
}

void test_metric_set() {
  uint32_t space[600] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 600));
  const RegisterWrite writes[] = {{0xd00, 1}, {0x9888, 0x12345678}, {0xe458, 7}};
  CHECK(emit_oa_metric_set(w, ArrayView<const RegisterWrite>(writes, 3)) == MemStatus::Ok);
  CHECK(w.count() == 7);
  CHECK(space[0] == 0x11000005u);   // MI_LOAD_REGISTER_IMM, 3 registers
  CHECK(space[1] == 0xd00 && space[2] == 1 && space[3] == 0x9888 && space[4] == 0x12345678u && space[5] == 0xe458 && space[6] == 7);

  // A disallowed register anywhere: nothing written.
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 600));
  const RegisterWrite bad[] = {{0xd00, 1}, {0x2000 + 0x9c, 0}};
  CHECK(emit_oa_metric_set(w2, ArrayView<const RegisterWrite>(bad, 2)) == MemStatus::BadArgument);
  CHECK(w2.count() == 0);
  CHECK(emit_oa_metric_set(w2, ArrayView<const RegisterWrite>()) == MemStatus::BadArgument);

  // 130 registers: two LRIs (128 + 2).
  std::vector<RegisterWrite> many;
  for (uint32_t i = 0; i < 130; ++i) many.push_back({0xd940 + 4 * (i % 16), i});
  CHECK(oa_metric_set_dwords(130) == 262);
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 600));
  CHECK(emit_oa_metric_set(w3, ArrayView<const RegisterWrite>(many.data(), many.size())) == MemStatus::Ok);
  CHECK(w3.count() == 262);
  CHECK(space[0] == 0x110000ffu);
  CHECK(space[257] == 0x11000003u);
  // Not enough room: nothing written.
  IntelMemCommandWriter w4(ArrayView<uint32_t>(space, 261));
  CHECK(emit_oa_metric_set(w4, ArrayView<const RegisterWrite>(many.data(), many.size())) == MemStatus::NoSpace);
  CHECK(w4.count() == 0);
}

void test_enable_disable() {
  OaModel m;
  XeLpOa oa(m.regs, m.time);
  XeLpOaStream s;
  s.buffer = kBuffer;
  s.period_exponent = 5;
  CHECK(oa.open(s) == MemStatus::Ok);
  // Step 2 to 5 exactly.
  CHECK(m.regs.wrote_exactly({{reg::oa::kOagOastatus, 0},
                              {reg::oa::kOagOaheadptr, kBuffer},
                              {reg::oa::kOagOabuffer, kBuffer | (7u << 3) | 1u},
                              {reg::oa::kOagOatailptr, kBuffer},
                              {reg::oa::kOagOaDebug, 0x00600060u},
                              {reg::oa::kOagOaDebug, 0x00020000u},
                              {reg::oa::kOagOaglbctxctrl, 1u | 2u | (5u << 2)},
                              {reg::oa::kSqcnt1, 0x40000003u}}));
  CHECK(oa.open(s) == MemStatus::Busy);
  const uint64_t before = m.time.now_us();
  const uint64_t mark = m.regs.write_count();
  CHECK(oa.start() == MemStatus::Ok);
  CHECK(m.time.now_us() - before >= oa::kNoaSettleUs);
  CHECK(m.regs.wrote_exactly({{reg::oa::kOagOastatus, 0},
                              {reg::oa::kOagOaheadptr, kBuffer},
                              {reg::oa::kOagOabuffer, kBuffer | (7u << 3) | 1u},
                              {reg::oa::kOagOatailptr, kBuffer},
                              {reg::oa::kOagOacontrol, (5u << 2) | 1u}},
                             mark));
  CHECK(oa.start() == MemStatus::NotReady);

  // Reports: the tail 3 reports on; reading and consuming.
  m.regs.poke(reg::oa::kOagOatailptr, kBuffer + 3 * 256 + 0x40);   // a partly written fourth report is not counted
  uint32_t off = 1, bytes = 1;
  CHECK(oa.pending(&off, &bytes) == MemStatus::Ok);
  CHECK(off == 0 && bytes == 768);
  CHECK(oa.consume(1024) == MemStatus::BadArgument);   // past the tail
  CHECK(oa.consume(100) == MemStatus::BadArgument);
  CHECK(oa.consume(512) == MemStatus::Ok);
  CHECK(m.regs.peek(reg::oa::kOagOaheadptr) == kBuffer + 512);
  CHECK(oa.pending(&off, &bytes) == MemStatus::Ok);
  CHECK(off == 512 && bytes == 256);
  // Wrap: the tail behind the head.
  CHECK(oa.consume(256) == MemStatus::Ok);
  m.regs.poke(reg::oa::kOagOatailptr, kBuffer + 256);
  CHECK(oa.pending(&off, &bytes) == MemStatus::Ok);
  CHECK(off == 768 && bytes == (16u << 20) - 512);
  // A tail outside the buffer.
  m.regs.poke(reg::oa::kOagOatailptr, kBuffer - 64);
  CHECK(oa.pending(&off, &bytes) == MemStatus::Invalid);
  m.regs.poke(reg::oa::kOagOatailptr, kBuffer + (16u << 20));
  CHECK(oa.pending(&off, &bytes) == MemStatus::Invalid);

  m.regs.poke(reg::oa::kOagOastatus, oa::kStatusBufferOverflow);
  CHECK(oa.status(true) == oa::kStatusBufferOverflow);
  CHECK(m.regs.peek(reg::oa::kOagOastatus) == 0);

  // Close: disable then the NOA and perf enables off.
  const uint64_t mark2 = m.regs.write_count();
  CHECK(oa.close() == MemStatus::Ok);
  CHECK(m.regs.wrote_exactly({{reg::oa::kOagOacontrol, 0},
                              {reg::oa::kOaTlbInvCr, 1},
                              {reg::oa::kRpmConfig1, 0x10},
                              {reg::oa::kSqcnt1, 0x3}},
                             mark2));
  CHECK(!oa.is_open());
  CHECK(oa.close() == MemStatus::NotReady);
  CHECK(m.regs.violations().empty());
}

void test_options_and_failures() {
  OaModel m;
  XeLpOa oa(m.regs, m.time);
  XeLpOaStream s;
  s.buffer = kBuffer + 0x1000;
  CHECK(oa.open(s) == MemStatus::BadArgument);
  s.buffer = 0;
  CHECK(oa.open(s) == MemStatus::BadArgument);
  s.buffer = kBuffer;
  s.period_exponent = 30;
  CHECK(oa.open(s) == MemStatus::BadArgument);
  s.period_exponent = 0;
  s.format = 32;
  CHECK(oa.open(s) == MemStatus::BadArgument);
  CHECK(m.regs.write_count() == 0);

  // No periodic reports, no context-switch reports.
  s.format = oa::kFormatA32u40A4u32B8C8;
  s.periodic = false;
  s.reports_in_buffer = false;
  CHECK(oa.open(s) == MemStatus::Ok);
  CHECK(m.regs.writes_to(reg::oa::kOagOaDebug) == (std::vector<uint64_t>{0x00600060u, 0x00020002u}));
  CHECK(m.regs.writes_to(reg::oa::kOagOaglbctxctrl) == (std::vector<uint64_t>{0}));
  CHECK(oa.start() == MemStatus::Ok);

  // The enable bit stays set: Timeout after 50 ms, the TLB not touched, the control written 0.
  m.stuck_enable = true;
  bool tlb = true;
  const uint64_t t0 = m.time.now_us();
  CHECK(oa.stop(&tlb) == MemStatus::Timeout);
  CHECK(!tlb);
  CHECK(m.time.now_us() - t0 >= oa::kDisableTimeoutUs);
  CHECK(m.regs.writes_to(reg::oa::kOaTlbInvCr).empty());
  // The TLB invalidation never clears.
  m.stuck_enable = false;
  m.regs.define(reg::oa::kOaTlbInvCr).self_clearing(0, 0);
  CHECK(oa.stop(&tlb) == MemStatus::Timeout);
  CHECK(tlb);
  CHECK(oa.close() == MemStatus::Ok);   // not started any more: no stop
  CHECK((m.regs.peek(reg::oa::kSqcnt1) & oa::kSqcnt1PerfEnable) == 0);

  // A dead device.
  OaModel d;
  XeLpOa dead(d.regs, d.time);
  d.regs.set_dead(true);
  XeLpOaStream ok;
  ok.buffer = kBuffer;
  CHECK(dead.open(ok) == MemStatus::Dead);
}

void test_context_values() {
  const XeLpOarContext on = oar_context_values(true);
  CHECK(on.oar_control == ((5u << 1) | 1u));
  CHECK(on.context_control == 0x01000100u);
  const XeLpOarContext off = oar_context_values(false);
  CHECK(off.oar_control == 0 && off.context_control == 0x01000000u);
}

void test_report() {
  uint32_t r[64] = {};
  r[0] = (0x1u << 19) | (1u << 16) | 0x5;
  r[1] = 1000;
  r[2] = 0x42;
  r[3] = 777;
  for (uint32_t i = 0; i < 32; ++i) r[4 + i] = 0x10000000u + i;
  for (uint32_t i = 0; i < 4; ++i) r[36 + i] = 0x2000 + i;
  r[40] = 0x04030201u;   // high bytes of A0..A3
  r[47] = 0xff000000u;   // high byte of A31
  for (uint32_t i = 0; i < 8; ++i) r[48 + i] = 0xb0 + i, r[56 + i] = 0xc0 + i;
  XeLpOaReport out;
  CHECK(decode_oa_report(ArrayView<const uint32_t>(r, 64), &out));
  CHECK(out.reason == oa::kReasonTimer && out.context_valid);
  CHECK(out.timestamp == 1000 && out.context_id == 0x42 && out.gpu_ticks == 777);
  CHECK(out.a[0] == 0x0110000000ull && out.a[1] == 0x0210000001ull && out.a[3] == 0x0410000003ull);
  CHECK(out.a[4] == 0x10000004ull);
  CHECK(out.a[31] == 0xff1000001full);
  CHECK(out.a[32] == 0x2000 && out.a[35] == 0x2003);
  CHECK(out.b[7] == 0xb7 && out.c[0] == 0xc0);
  // Truncated reports are refused at every length.
  for (uint32_t n = 0; n < 64; ++n) {
    XeLpOaReport keep;
    keep.timestamp = 99;
    CHECK(!decode_oa_report(ArrayView<const uint32_t>(r, n), &keep));
    CHECK(keep.timestamp == 99);
  }
  // Bit flips: a report is never refused for its content (every bit pattern is a valid counter value).
  for (uint32_t bit = 0; bit < 64 * 32; ++bit) {
    uint32_t f[64];
    for (uint32_t i = 0; i < 64; ++i) f[i] = r[i];
    f[bit / 32] ^= 1u << (bit % 32);
    XeLpOaReport o;
    CHECK(decode_oa_report(ArrayView<const uint32_t>(f, 64), &o));
  }
}

}  // namespace

int main() {
  test_allow_list();
  test_metric_set();
  test_enable_disable();
  test_options_and_failures();
  test_context_values();
  test_report();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpOaTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelXeLpOaTest: all passed\n");
  return 0;
}
