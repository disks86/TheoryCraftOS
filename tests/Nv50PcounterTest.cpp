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

// PCOUNTER (K1) against docs/Hardware/Nvidia/NV50Tesla.Pcounter.md: the domains of every chip (1), the generated signal tables and
// their lookup (7), the trailer (3), the `_OP` words with the per-revision selections (3), CTRL (4), and the three modes run on the
// register model of tests/FakeNv50Pcounter.hpp (5.1 single-event with its PRE wait, periods and threshold; 5.2 quad-event with swaps,
// acknowledges and overflow; 5.3 record mode with packets in a VM buffer, the limit, the shared record target and a buffer fault that
// leaves the domain stuck), the packet decoder with truncation and bit flips, and the refusals (chip revisions, bad buffers, a dead
// device).
#include <string.h>
#include <vector>
#include "FakeNv50Check.hpp"
#include "FakeNv50Pcounter.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pcounter.hpp"

using namespace hardware::nv_nv50;
using nv50test::FakeNv50Pcounter;
using S = Nv50PcounterStatus;
using L = Nv50PcounterLookup;
using C = Nv50PcounterClock;

namespace {

void domains() {
  CHECK(nv50_pcounter_domains(nv50test::chip(0x50)) == 5);
  CHECK(nv50_pcounter_domains(nv50test::chip(0xaa)) == 7);
  CHECK(nv50_pcounter_domains(nv50test::chip(0xac)) == 7);
  for (uint16_t c : {0x84, 0x86, 0x92, 0x94, 0x96, 0x98, 0xa0, 0xa3, 0xa5, 0xa8, 0xaf}) CHECK(nv50_pcounter_domains(nv50test::chip(c)) == 8);
  const Nv50Chip g80 = nv50test::chip(0x50), mcp77 = nv50test::chip(0xaa), g84 = nv50test::chip(0x84);
  CHECK(nv50_pcounter_clock(g80, 4).value() == C::Memory && !nv50_pcounter_clock(g80, 5).has_value());
  CHECK(!nv50_pcounter_domain(g80, C::CoreC).has_value() && !nv50_pcounter_domain(g80, C::Vdec).has_value());
  CHECK(nv50_pcounter_domain(mcp77, C::CoreC).value() == 4 && nv50_pcounter_domain(mcp77, C::Vdec).value() == 5);
  CHECK(nv50_pcounter_domain(mcp77, C::CoreD).value() == 6 && !nv50_pcounter_domain(mcp77, C::Memory).has_value());
  CHECK(nv50_pcounter_domain(g84, C::Memory).value() == 4 && nv50_pcounter_domain(g84, C::CoreD).value() == 7);
  CHECK(nv50_pcounter_table(g84, 6).value() == Nv50PcounterTable::VdecVp2);
  CHECK(nv50_pcounter_table(nv50test::chip(0xa0), 6).value() == Nv50PcounterTable::VdecVp2);
  CHECK(nv50_pcounter_table(nv50test::chip(0x98), 6).value() == Nv50PcounterTable::VdecVp3);
  CHECK(nv50_pcounter_table(mcp77, 5).value() == Nv50PcounterTable::VdecVp3);
  CHECK(nv50_pcounter_table(nv50test::chip(0xaf), 6).value() == Nv50PcounterTable::VdecVp3);
  CHECK(!nv50_pcounter_column(0x40).has_value() && nv50_pcounter_column(0xa3).value() == Nv50PcounterColumn::Gt215);
}

void signal_tables() {
  // The spans cover the rows once, in order.
  uint32_t next = 0;
  for (const Nv50PcounterTableSpan& span : kNv50PcounterTableSpans) {
    CHECK(span.first == next && span.count > 0);
    next += span.count;
  }
  CHECK(next == kNv50PcounterSignalRows);
  Nv50PcounterRange r;
  const Nv50Chip g80 = nv50test::chip(0x50), gt215 = nv50test::chip(0xa3), mcp77 = nv50test::chip(0xaa);
  CHECK(nv50_pcounter_find(g80, C::Host, "HOST_MEM_WR", &r) == L::Found && r.first == 0x00 && r.last == 0x00);
  CHECK(nv50_pcounter_find(gt215, C::Host, "HOST_MEM_WR", &r) == L::Found && r.first == 0x1a);
  CHECK(nv50_pcounter_find(gt215, C::Host, "PCOUNTER.USER", &r) == L::Found && r.first == 0x2a && r.last == 0x2b);
  CHECK(nv50_pcounter_find(nv50test::chip(0x84), C::Host, "PCOUNTER.USER", &r) == L::Absent);
  CHECK(nv50_pcounter_find(mcp77, C::Host, "HOST_MEM_WR", &r) == L::Unknown);
  CHECK(nv50_pcounter_find(mcp77, C::Memory, "PCOUNTER.TRAILER", &r) == L::NoDomain);
  CHECK(nv50_pcounter_find(g80, C::CoreA, "VFETCH.MUX", &r) == L::Found && r.first == 0x26 && r.last == 0x3f);
  // Rows of the same name by occurrence: the second ZCULL.??? of core A is 0x4f on G86.
  CHECK(nv50_pcounter_find(nv50test::chip(0x86), C::CoreA, "ZCULL.???", &r, 0) == L::Found && r.first == 0x07 && r.last == 0x0c);
  CHECK(nv50_pcounter_find(nv50test::chip(0x86), C::CoreA, "ZCULL.???", &r, 1) == L::Found && r.first == 0x4f);
  CHECK(nv50_pcounter_find(nv50test::chip(0x86), C::CoreA, "ZCULL.???", &r, 9) == L::NoSuchName);
  CHECK(nv50_pcounter_find(g80, C::CoreA, "NO.SUCH", &r) == L::NoSuchName);
  CHECK(nv50_pcounter_find(g80, C::CoreA, nullptr, &r) == L::NoSuchName);
  // The G96 `r28` is not guessed; the memory clock's `PCOUNTER,USER` is the USER row.
  CHECK(nv50_pcounter_find(nv50test::chip(0x96), C::Vdec, "PVP2.CG_IFACE_DISABLE", &r) == L::Unknown);
  CHECK(nv50_pcounter_find(nv50test::chip(0x94), C::Vdec, "PVP2.CG_IFACE_DISABLE", &r) == L::Found && r.first == 0x28);
  CHECK(nv50_pcounter_find(nv50test::chip(0xa8), C::Memory, "PCOUNTER.USER", &r) == L::Found && r.first == 0x37 && r.last == 0x38);
  CHECK(nv50_pcounter_find(gt215, C::Shader, "MPC2", &r) == L::Found && r.first == 0x08 && r.last == 0x0b);
  CHECK(nv50_pcounter_find(gt215, C::Shader, "PCOUNTER.USER", &r) == L::Found && r.first == 0x13 && r.last == 0x14);
  CHECK(nv50_pcounter_find(nv50test::chip(0x92), C::Shader, "PCOUNTER.USER", &r) == L::Absent);
  CHECK(nv50_pcounter_find(nv50test::chip(0x98), C::Vdec, "PVLD.FALCON", &r) == L::Found && r.first == 0x10 && r.last == 0x23);
  CHECK(nv50_pcounter_find(nv50test::chip(0xaf), C::CoreD, "THERM_ACCESS_BUSY", &r) == L::Found && r.first == 0xd3);
  // Every domain of every chip has its trailer; it starts 0x0c past the base on G84+ (0x0e on G80) and runs to base + 0x1f.
  for (uint16_t c : nv50test::kChipsets) {
    const Nv50Chip chip = nv50test::chip(c);
    for (uint32_t d = 0; d < nv50_pcounter_domains(chip); ++d) {
      const Optional<C> clock = nv50_pcounter_clock(chip, d);
      CHECK(clock.has_value());
      CHECK(nv50_pcounter_find(chip, clock.value(), "PCOUNTER.TRAILER", &r) == L::Found);
      const Optional<uint8_t> base = nv50_pcounter_trailer_base(chip, d);
      CHECK(base.has_value() && r.last == base.value() + 0x1f);
      CHECK(r.first == base.value() + (c == 0x50 ? 0x0e : 0x0c));
    }
    CHECK(!nv50_pcounter_trailer_base(chip, nv50_pcounter_domains(chip)).has_value());
  }
}

void trailer() {
  using T = Nv50PcounterTrailer;
  const Nv50Chip g84 = nv50test::chip(0x84), g80 = nv50test::chip(0x50), mcp77 = nv50test::chip(0xaa);
  CHECK(nv50_pcounter_trailer_signal(g84, 0, T::Always0).value() == 0x4c);
  CHECK(nv50_pcounter_trailer_signal(g84, 0, T::Periodic).value() == 0x4d);
  CHECK(nv50_pcounter_trailer_signal(g84, 0, T::WrcacheFlush).value() == 0x4e);
  CHECK(nv50_pcounter_trailer_signal(g84, 0, T::PmTrigger).value() == 0x4f);
  CHECK(nv50_pcounter_trailer_signal(g84, 0, T::Event, 0).value() == 0x57);
  CHECK(nv50_pcounter_trailer_signal(g84, 0, T::Event, 7).value() == 0x50);
  CHECK(nv50_pcounter_trailer_signal(g84, 1, T::Flag, 7).value() == 0xf8);
  CHECK(nv50_pcounter_trailer_signal(g84, 1, T::Flag, 0).value() == 0xff);
  CHECK(!nv50_pcounter_trailer_signal(g84, 0, T::Event, 8).has_value());
  CHECK(!nv50_pcounter_trailer_signal(g80, 0, T::Always0).has_value());
  CHECK(!nv50_pcounter_trailer_signal(g80, 0, T::WrcacheFlush).has_value());
  CHECK(nv50_pcounter_trailer_signal(g80, 0, T::PmTrigger).value() == 0x2f);
  CHECK(nv50_pcounter_trailer_signal(g80, 0, T::Event, 4).value() == 0x33);
  CHECK(!nv50_pcounter_trailer_signal(g80, 0, T::Event, 5).has_value());
  CHECK(!nv50_pcounter_trailer_signal(mcp77, 0, T::Flag, 7).has_value());
  CHECK(!nv50_pcounter_trailer_signal(g80, 5, T::PmTrigger).has_value());
}

void op_words() {
  using I = Nv50PcounterInput;
  const Nv50Chip g80 = nv50test::chip(0x50), g84 = nv50test::chip(0x84), g92 = nv50test::chip(0x92);
  Nv50PcounterOp op;
  op.truth = kPcArg0 & ~kPcArg1;
  CHECK(nv50_pcounter_op_word(g80, I::Pre, op).value() == 0x2222);
  op.previous_arg0 = true;
  op.previous_arg1 = true;
  CHECK(nv50_pcounter_op_word(g80, I::Event, op).value() == 0x32222);
  op = Nv50PcounterOp{};
  op.truth = kPcArg3;
  for (I input : {I::Pre, I::Start, I::SetFlag, I::ClrFlag}) {
    op.select = 1;
    CHECK(!nv50_pcounter_op_word(g84, input, op).has_value());
    CHECK(nv50_pcounter_op_word(g92, input, op).value() == (0xff00u | 1u << 18));
    op.select = 2;
    CHECK(nv50_pcounter_op_word(g92, input, op).value() == (0xff00u | 1u << 19));
    op.select = 4;
    CHECK(!nv50_pcounter_op_word(g92, input, op).has_value());
  }
  for (I input : {I::Event, I::Stop}) {
    op.select = 1;   // argument 3 = SETFLAG: every chip
    CHECK(nv50_pcounter_op_word(g80, input, op).value() == (0xff00u | 1u << 18));
    op.select = 2;
    CHECK(!nv50_pcounter_op_word(g84, input, op).has_value());
    CHECK(nv50_pcounter_op_word(g92, input, op).value() == (0xff00u | 1u << 19));
    op.select = 4;
    CHECK(!nv50_pcounter_op_word(g84, input, op).has_value());
    CHECK(nv50_pcounter_op_word(g92, input, op).value() == (0xff00u | 1u << 20));
    op.select = 5;   // bit 20 only applies with bit 18 clear
    CHECK(!nv50_pcounter_op_word(g92, input, op).has_value());
  }
  op.select = 8;
  CHECK(!nv50_pcounter_op_word(g92, I::Event, op).has_value());
}

void ctrl_words() {
  const Nv50Chip g80 = nv50test::chip(0x50), g84 = nv50test::chip(0x84);
  Nv50PcounterConfig c;
  CHECK(nv50_pcounter_ctrl_word(g80, c).value() == 0);
  c.mode = Nv50PcounterMode::Quad;
  c.counter = Nv50PcounterCounterMode::ExtraB6EventB2;
  c.sum_periods = true;
  c.event_import_pulse = true;
  c.flag_import_pulse = true;
  CHECK(nv50_pcounter_ctrl_word(g80, c).value() == (1u | 4u << 4 | 1u << 8 | 1u << 11 | 1u << 13));
  c.periodic = 7;
  CHECK(!nv50_pcounter_ctrl_word(g80, c).has_value());
  CHECK(nv50_pcounter_ctrl_word(g84, c).value() == (1u | 4u << 4 | 1u << 8 | 1u << 11 | 1u << 13 | 7u << 21));
  c.periodic = 8;
  CHECK(!nv50_pcounter_ctrl_word(g84, c).has_value());
  c = Nv50PcounterConfig{};
  c.mode = Nv50PcounterMode::Record;
  c.record_short = true;
  CHECK(!nv50_pcounter_ctrl_word(g80, c).has_value());
  CHECK(nv50_pcounter_ctrl_word(g84, c).value() == (2u | 1u << 20));
  c.mode = Nv50PcounterMode::Single;
  CHECK(!nv50_pcounter_ctrl_word(g84, c).has_value());   // the format is a record-mode field
  c.record_short = false;
  c.swap_on_signal = true;
  CHECK(!nv50_pcounter_ctrl_word(g84, c).has_value());   // the swap signal is a quad-mode field
  c.counter = static_cast<Nv50PcounterCounterMode>(5);
  c.swap_on_signal = false;
  CHECK(!nv50_pcounter_ctrl_word(g84, c).has_value());
  CHECK(nv50_pcounter_share_ppm(1, 4) == 250000 && nv50_pcounter_share_ppm(5, 0) == 0 && nv50_pcounter_share_ppm(9, 3) == 1000000);
}

// A single-event configuration on core clock A of a G84: EVENT = signal 0x10, START = 0x20, STOP = 0x21, PRE = 0x22.
Nv50PcounterConfig single_config() {
  Nv50PcounterConfig c;
  c.event_src[0] = 0x10;
  c.start_src[0] = 0x20;
  c.stop_src[0] = 0x21;
  c.pre_src[0] = 0x22;
  c.event.truth = kPcArg0;
  c.start.truth = kPcArg0;
  c.stop.truth = kPcArg0;
  c.pre.truth = kPcArg0;
  return c;
}

void pulse(FakeNv50Pcounter& m, uint32_t d, uint32_t signal) {
  m.signal(d, signal, true);
  m.tick(d);
  m.signal(d, signal, false);
}

void single_mode() {
  const Nv50Chip chip = nv50test::chip(0x84);
  FakeNv50Pcounter m(chip);
  Nv50Pcounter pc;
  CHECK(pc.init(chip, m) == S::Ok && pc.domains() == 8);
  m.clear_log();
  Nv50PcounterConfig c = single_config();
  c.pre_count = 1;    // two PRE pulses
  c.stop_count = 1;   // two periods
  c.threshold = 3;
  CHECK(pc.start(1, c) == S::Ok && pc.running(1));
  // CTRL first, PRE_OP last, SPEC_SRC tied to the always-0 trailer signal of core A (0xec).
  CHECK(!m.writes().empty() && m.writes().front().offset == nv50_pc_reg(kPcCtrl, 1));
  CHECK(m.writes().back().offset == nv50_pc_reg(kPcPreOp, 1) && m.writes().back().value == kPcArg0);
  bool spec = false;
  for (const auto& w : m.writes()) spec |= w.offset == nv50_pc_reg(kPcSpecSrc, 1) && w.value == 0xec;
  CHECK(spec);
  CHECK(m.single_state(1) == 1);   // WAIT_PRE
  pulse(m, 1, 0x22);
  CHECK(m.single_state(1) == 1);
  pulse(m, 1, 0x22);
  CHECK(m.single_state(1) == 2);   // WAIT_START after CTR_PRE + 1 pulses
  // Period 1: 4 cycles of which 2 with EVENT (below the threshold of 3), then STOP.
  pulse(m, 1, 0x20);
  m.signal(1, 0x10, true);
  m.tick(1, 2);
  m.signal(1, 0x10, false);
  m.tick(1, 1);
  pulse(m, 1, 0x21);
  Nv50PcounterSample s;
  CHECK(pc.read(1, &s) == S::Ok);
  CHECK(s.single == Nv50PcounterSingleState::WaitStart && s.cycles == 4 && s.event == 2 && s.start == 0 && s.stop == 0);
  // Period 2: 3 EVENT cycles out of 5: CTR_START counts the period; CTR_STOP was 0, so the run ends.
  pulse(m, 1, 0x20);
  m.signal(1, 0x10, true);
  m.tick(1, 3);
  m.signal(1, 0x10, false);
  m.tick(1, 1);
  pulse(m, 1, 0x21);
  CHECK(pc.read(1, &s) == S::Ok);
  CHECK(s.single == Nv50PcounterSingleState::Inactive && s.cycles == 5 && s.event == 3 && s.start == 1);
  CHECK(nv50_pcounter_share_ppm(s.event, s.cycles) == 600000);
  // Summed periods: CTR_EVENT keeps the first period's count.
  c.sum_periods = true;
  c.pre_count = 0;
  CHECK(pc.start(1, c) == S::Ok);
  pulse(m, 1, 0x22);
  for (int period = 0; period < 2; ++period) {
    pulse(m, 1, 0x20);
    m.signal(1, 0x10, true);
    m.tick(1, 2);
    m.signal(1, 0x10, false);
    pulse(m, 1, 0x21);
  }
  CHECK(pc.read(1, &s) == S::Ok && s.event == 4 && s.single == Nv50PcounterSingleState::Inactive);
  // EXTRA_B4: CTR_PRE adds START_SRC[3:0] every counting cycle (sources 1-3 at signals 0x31-0x33).
  c = single_config();
  c.counter = Nv50PcounterCounterMode::ExtraB4;
  c.start_src[1] = 0x31;
  c.start_src[3] = 0x33;
  CHECK(pc.start(1, c) == S::Ok);
  pulse(m, 1, 0x22);
  pulse(m, 1, 0x20);
  m.signal(1, 0x31, true);
  m.signal(1, 0x33, true);
  m.tick(1, 3);   // B4 = 0b1010 = 10 per cycle
  m.signal(1, 0x31, false);
  m.signal(1, 0x33, false);
  pulse(m, 1, 0x21);
  CHECK(pc.read(1, &s) == S::Ok && s.pre == 30);
  // The flag: SETFLAG = START_SRC[2] (argument 0), CLRFLAG = PRE_SRC[2] (argument 0).
  c = single_config();
  c.start_src[2] = 0x40;
  c.pre_src[2] = 0x41;
  c.setflag.truth = kPcArg0;
  c.clrflag.truth = kPcArg0;
  CHECK(pc.start(1, c) == S::Ok);
  pulse(m, 1, 0x40);
  CHECK(m.flag(1));
  pulse(m, 1, 0x41);
  CHECK(!m.flag(1));
  // stop(): back to single mode, the count ended.
  CHECK(pc.stop(1) == S::Ok && !pc.running(1) && m.single_state(1) == 0);
  CHECK(m.violations().empty());
}

void quad_mode() {
  const Nv50Chip chip = nv50test::chip(0x94);
  FakeNv50Pcounter m(chip);
  Nv50Pcounter pc;
  CHECK(pc.init(chip, m) == S::Ok);
  Nv50PcounterConfig c = single_config();
  c.mode = Nv50PcounterMode::Quad;
  m.force_quad_state(2, 1);   // left VALID by an earlier user: start() acknowledges until EMPTY
  CHECK(pc.start(2, c) == S::Ok);
  Nv50PcounterSample s;
  bool got = true;
  CHECK(pc.collect(2, &s, &got) == S::Ok && !got);
  m.signal(2, 0x10, true);
  m.tick(2, 3);
  m.signal(2, 0x10, false);
  m.tick(2, 7);
  pulse(m, 2, 0x21);
  CHECK(pc.swap(2) == S::Ok);
  CHECK(pc.collect(2, &s, &got) == S::Ok && got && !s.overflowed);
  CHECK(s.cycles == 11 && s.event == 3 && s.stop == 1);
  CHECK(pc.collect(2, &s, &got) == S::Ok && !got);
  // Two swaps without an acknowledge: OVERFLOW, the later set is read and both are acknowledged.
  m.tick(2, 4);
  CHECK(pc.swap(2) == S::Ok);
  m.tick(2, 6);
  CHECK(pc.swap(2) == S::Ok);
  CHECK(pc.collect(2, &s, &got) == S::Ok && got && s.overflowed && s.cycles == 6);
  CHECK(pc.collect(2, &s, &got) == S::Ok && !got);
  // The SWAP signal (G84+): signal 0x50 swaps; the swap cycle counts in the new period.
  c.swap_on_signal = true;
  c.swap_signal = 0x50;
  CHECK(pc.start(2, c) == S::Ok);
  m.tick(2, 5);
  m.signal(2, 0x50, true);
  m.tick(2, 1);
  m.signal(2, 0x50, false);
  CHECK(pc.collect(2, &s, &got) == S::Ok && got && s.cycles == 5);
  // An undefined QUAD_STATE.
  m.force_quad_state(2, 2);
  CHECK(pc.collect(2, &s, &got) == S::NoResponse && !got);
  m.force_quad_state(2, 0);
  // Quad calls on a single-mode domain.
  CHECK(pc.swap(3) == S::NotConfigured && pc.collect(3, &s, &got) == S::NotConfigured);
  CHECK(m.violations().empty());
  // G80: no SWAP input (SPEC_SRC is G84+), and its quad mode swaps by the PRE_OP write only; no SPEC_SRC write.
  const Nv50Chip g80 = nv50test::chip(0x50);
  FakeNv50Pcounter m80(g80);
  Nv50Pcounter pc80;
  CHECK(pc80.init(g80, m80) == S::Ok);
  CHECK(pc80.start(0, c) == S::NotSupported);
  c.swap_on_signal = false;
  CHECK(pc80.start(0, c) == S::Ok);
  m80.tick(0, 9);
  CHECK(pc80.swap(0) == S::Ok && pc80.collect(0, &s, &got) == S::Ok && got && s.cycles == 9);
  c.periodic = 1;
  CHECK(pc80.start(0, c) == S::NotSupported);
  CHECK(m80.violations().empty());
}

constexpr uint64_t kInstance = 0x00230000;   // a channel's instance block
constexpr uint32_t kDma = 0x0123;            // its DMA object's offset >> 4

Nv50PcounterConfig record_config(bool shrt) {
  Nv50PcounterConfig c;
  c.mode = Nv50PcounterMode::Record;
  c.record_short = shrt;
  c.pre_src[0] = 0x10;    // counter 0
  c.event_src[1] = 0x11;  // counter 9
  c.stop_src[0] = 0x21;
  c.stop.truth = kPcArg0;
  return c;
}

void record_mode() {
  const Nv50Chip chip = nv50test::chip(0x92);
  FakeNv50Pcounter m(chip);
  Nv50Pcounter pc;
  CHECK(pc.init(chip, m) == S::Ok);
  const uint64_t va = 0x12'3456'0000ull;   // above 4 GiB: RECORD_ADDRESS_HIGH = 0x12
  m.map_record_memory(kInstance, kDma, va, 4 * kNv50PcounterLongPacket);
  m.clear_log();
  CHECK(pc.start_record(2, record_config(false), kInstance, kDma, va, 4 * kNv50PcounterLongPacket) == S::Ok && pc.recording());
  CHECK(m.bound() && m.bound_channel() == (kInstance >> 12) && m.bound_dma() == kDma);
  // The order of 5.3: CTRL first, RECORD_DMA before RECORD_CHAN, then high, limit, start.
  std::vector<uint32_t> order;
  for (const auto& w : m.writes()) {
    if (w.offset == nv50_pc_reg(kPcCtrl, 2) || w.offset == kPcRecordDma || w.offset == kPcRecordChan ||
        w.offset == nv50_pc_reg(kPcRecordAddressHigh, 2) || w.offset == nv50_pc_reg(kPcRecordLimit, 2) ||
        w.offset == nv50_pc_reg(kPcRecordStart, 2))
      order.push_back(w.offset);
  }
  CHECK((order == std::vector<uint32_t>{nv50_pc_reg(kPcCtrl, 2), kPcRecordDma, kPcRecordChan, nv50_pc_reg(kPcRecordAddressHigh, 2),
                                         nv50_pc_reg(kPcRecordLimit, 2), nv50_pc_reg(kPcRecordStart, 2)}));
  // Packet 1: 3 cycles with signal 0x10, then STOP; packet 2: signal 0x11 twice.
  m.signal(2, 0x10, true);
  m.tick(2, 3);
  m.signal(2, 0x10, false);
  pulse(m, 2, 0x21);
  m.signal(2, 0x11, true);
  m.tick(2, 2);
  m.signal(2, 0x11, false);
  pulse(m, 2, 0x21);
  Nv50PcounterRecordProgress p;
  CHECK(pc.record_progress(2, &p) == S::Ok && p.packets == 2 && p.bytes_written == 64 && !p.full && !p.faulted);
  CHECK(p.next_va == va + 64);
  ConstByteView memory(m.memory().data(), m.memory().size());
  Optional<Nv50PcounterPacket> packet = nv50_pcounter_decode_packet(memory, false);
  CHECK(packet.has_value() && packet.value().cycles == 4 && packet.value().stops == 1 && packet.value().counters[0] == 3);
  CHECK(packet.value().counter_count == 12 && packet.value().counters[9] == 0);
  packet = nv50_pcounter_decode_packet(memory.subview(32), false);
  CHECK(packet.has_value() && packet.value().cycles == 7 && packet.value().counters[9] == 2 && packet.value().counters[0] == 0);
  // Two more packets fill the buffer; the next STOP writes nothing.
  pulse(m, 2, 0x21);
  pulse(m, 2, 0x21);
  CHECK(pc.record_progress(2, &p) == S::Ok && p.packets == 4 && p.full);
  pulse(m, 2, 0x21);
  CHECK(pc.record_progress(2, &p) == S::Ok && p.packets == 4);
  CHECK(pc.restart_record(2) == S::Ok && pc.record_progress(2, &p) == S::Ok && p.packets == 0 && !p.full);
  // A second domain shares the target; another channel is refused while either records.
  m.clear_log();
  CHECK(pc.start_record(5, record_config(true), kInstance, kDma, va + 0x1000, 16) == S::Ok);
  for (const auto& w : m.writes()) CHECK(w.offset != kPcRecordChan);   // already bound
  CHECK(pc.start_record(6, record_config(true), kInstance + 0x10000, kDma, va, 16) == S::Busy);
  CHECK(pc.start_record(6, record_config(true), kInstance, kDma + 1, va, 16) == S::Busy);
  CHECK(pc.stop(5) == S::Ok && m.bound());
  // The channel goes away: every domain recording into it stops and the target is unbound.
  CHECK(pc.release_channel(kInstance + 0x1000) == 0);
  CHECK(pc.release_channel(kInstance) == 1 && !pc.recording() && !m.bound() && !pc.running(2));
  CHECK(m.violations().empty());
}

void record_refusals_and_fault() {
  const Nv50Chip g92 = nv50test::chip(0x92), g84 = nv50test::chip(0x84), g80 = nv50test::chip(0x50);
  FakeNv50Pcounter m(g92);
  Nv50Pcounter pc;
  CHECK(pc.init(g92, m) == S::Ok);
  const Nv50PcounterConfig c = record_config(false);
  m.clear_log();
  CHECK(pc.start_record(0, c, kInstance, kDma, 0x1008, 64) == S::BadArgument);            // not 16-byte aligned
  CHECK(pc.start_record(0, c, kInstance, kDma, 0x1000, 48) == S::BadArgument);            // not whole LONG packets
  CHECK(pc.start_record(0, c, kInstance, kDma, 0x1000, 0) == S::BadArgument);
  CHECK(pc.start_record(0, c, kInstance, kDma, 0xffffffe0ull, 64) == S::BadArgument);     // crosses 4 GiB
  CHECK(pc.start_record(0, c, kInstance, kDma, (uint64_t{1} << 40) - 32, 64) == S::BadArgument);
  CHECK(pc.start_record(0, c, kInstance, kDma, ~uint64_t{0} - 15, 32) == S::BadArgument);
  CHECK(pc.start_record(0, c, kInstance + 0x800, kDma, 0x1000, 64) == S::BadArgument);    // instance not 4 KiB aligned
  CHECK(pc.start_record(0, c, 0, kDma, 0x1000, 64) == S::BadArgument);
  CHECK(pc.start_record(0, c, kInstance, 0, 0x1000, 64) == S::BadArgument);
  CHECK(pc.start_record(0, c, kInstance, 0x10000, 0x1000, 64) == S::BadArgument);
  CHECK(pc.start_record(8, c, kInstance, kDma, 0x1000, 64) == S::NoDomain);
  CHECK(pc.start_record(0, single_config(), kInstance, kDma, 0x1000, 64) == S::BadArgument);
  CHECK(pc.start(0, c) == S::BadArgument);   // record configurations go to start_record()
  CHECK(m.writes().empty());
  // G84-G86 have no high byte: a buffer above 4 GiB is refused, one below needs no RECORD_ADDRESS_HIGH write.
  FakeNv50Pcounter m84(g84);
  Nv50Pcounter pc84;
  CHECK(pc84.init(g84, m84) == S::Ok);
  CHECK(pc84.start_record(0, c, kInstance, kDma, 0x1'0000'0000ull, 64) == S::BadArgument);
  m84.map_record_memory(kInstance, kDma, 0x8000, 64);
  CHECK(pc84.start_record(0, c, kInstance, kDma, 0x8000, 64) == S::Ok);
  CHECK(m84.violations().empty());
  // G80 has no record mode.
  FakeNv50Pcounter m80(g80);
  Nv50Pcounter pc80;
  CHECK(pc80.init(g80, m80) == S::Ok);
  CHECK(pc80.start_record(0, c, kInstance, kDma, 0x8000, 64) == S::NotSupported);
  CHECK(pc80.hold(true, false) == S::NotSupported && pc80.user_trigger(0, 1) == S::NotSupported);
  CHECK(m80.violations().empty());
  // A buffer the VM does not map: the first packet faults, the domain is stuck, also for a new driver instance on the same GPU.
  m.map_record_memory(kInstance, kDma, 0x20000, 32);
  CHECK(pc.start_record(1, c, kInstance, kDma, 0x40000, 64) == S::Ok);
  pulse(m, 1, 0x21);
  Nv50PcounterRecordProgress p;
  CHECK(pc.record_progress(1, &p) == S::Ok && p.faulted && pc.stuck(1));
  CHECK(pc.start(1, single_config()) == S::Stuck && pc.restart_record(1) == S::Stuck);
  CHECK(pc.stop(1) == S::Ok && pc.stuck(1));
  Nv50Pcounter again;
  CHECK(again.init(g92, m) == S::Ok && again.stuck(1) && !again.stuck(0));
  CHECK(again.start(1, single_config()) == S::Stuck);
  CHECK(m.violations().empty());
}

void decoder() {
  uint8_t bytes[32];
  for (uint32_t i = 0; i < 32; ++i) bytes[i] = static_cast<uint8_t>(0x11 * (i + 1));
  const ConstByteView view(bytes, 32);
  Optional<Nv50PcounterPacket> p = nv50_pcounter_decode_packet(view, false);
  CHECK(p.has_value() && p.value().cycles == 0x665544332211ull && p.value().stops == (0x8877 & 0xfff));
  CHECK(p.value().counters[0] == 0xaa99 && p.value().counters[11] == 0x200f);
  p = nv50_pcounter_decode_packet(view, true);
  CHECK(p.has_value() && p.value().counter_count == 4 && p.value().counters[3] == 0x10ff && p.value().counters[4] == 0);
  // Truncation: every length short of a packet is refused.
  for (uint32_t n = 0; n < 32; ++n) CHECK(!nv50_pcounter_decode_packet(view.first(n), false).has_value());
  for (uint32_t n = 0; n < 16; ++n) CHECK(!nv50_pcounter_decode_packet(view.first(n), true).has_value());
  CHECK(!nv50_pcounter_decode_packet(ConstByteView(), true).has_value());
  // Bit flips: every flip decodes, and changes exactly the field it lands in (bits 15:12 of the STOP word are not part of it).
  const Nv50PcounterPacket base = nv50_pcounter_decode_packet(view, false).value();
  for (uint32_t bit = 0; bit < 256; ++bit) {
    uint8_t flipped[32];
    memcpy(flipped, bytes, 32);
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const Optional<Nv50PcounterPacket> q = nv50_pcounter_decode_packet(ConstByteView(flipped, 32), false);
    CHECK(q.has_value());
    if (!q.has_value()) continue;
    const uint32_t word = bit / 16, in_word = bit % 16;
    uint32_t changed = 0;
    changed += q.value().cycles != base.cycles;
    changed += q.value().stops != base.stops;
    for (uint32_t i = 0; i < 12; ++i) changed += q.value().counters[i] != base.counters[i];
    if (word == 3 && in_word >= 12) CHECK(changed == 0);
    else CHECK(changed == 1);
    if (word < 3) CHECK((q.value().cycles ^ base.cycles) == uint64_t{1} << bit);
  }
}

void registers_and_dead() {
  const Nv50Chip gt215 = nv50test::chip(0xa3);
  FakeNv50Pcounter m(gt215);
  Nv50Pcounter pc;
  CHECK(pc.read(0, nullptr) == S::BadArgument);
  Nv50PcounterSample s;
  CHECK(pc.read(0, &s) == S::NotConfigured);   // before init
  CHECK(pc.init(gt215, m) == S::Ok);
  CHECK(pc.user_trigger(0, 0xf) == S::Ok && pc.user_trigger(0, 0x10) == S::BadArgument && pc.user_trigger(8, 1) == S::NoDomain);
  CHECK(pc.hold(true, true) == S::Ok && m.gctrl() == (kPcGctrlRecordReset | kPcGctrlPeriodicReset));
  CHECK(pc.hold(false, false) == S::Ok && m.gctrl() == 0);
  m.signal(3, 0x47, true);
  bool level = false;
  CHECK(pc.signal(3, 0x47, &level) == S::Ok && level);
  CHECK(pc.signal(3, 0x46, &level) == S::Ok && !level);
  CHECK(pc.signal(8, 0, &level) == S::NoDomain && pc.signal(0, 0, nullptr) == S::BadArgument);
  Nv50PcounterConfig c = single_config();
  c.event_src[2] = 0x47;
  CHECK(pc.start(3, c) == S::Ok);
  uint16_t bits = 0;
  CHECK(pc.source_status(3, &bits) == S::Ok && bits == (1u << 10));
  // The trailer drives PERIODIC: period 1 = a pulse every 0x400 cycles, counted as EVENT.
  const Optional<uint8_t> periodic = nv50_pcounter_trailer_signal(gt215, 0, Nv50PcounterTrailer::Periodic);
  CHECK(periodic.has_value());
  c = single_config();
  c.mode = Nv50PcounterMode::Quad;
  c.periodic = 1;
  c.event_src[0] = periodic.value();
  CHECK(pc.start(0, c) == S::Ok);
  m.tick(0, 0x1000);
  bool got = false;
  CHECK(pc.swap(0) == S::Ok && pc.collect(0, &s, &got) == S::Ok && got && s.cycles == 0x1000 && s.event == 4);
  CHECK(m.violations().empty());
  // Every domain of every chip starts and stops in single and quad mode without touching a register the chip lacks.
  for (uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip chip = nv50test::chip(chipset);
    FakeNv50Pcounter model(chip);
    Nv50Pcounter counter;
    CHECK(counter.init(chip, model) == S::Ok);
    for (uint32_t d = 0; d < counter.domains(); ++d) {
      Nv50PcounterConfig q = single_config();
      CHECK(counter.start(d, q) == S::Ok);
      q.mode = Nv50PcounterMode::Quad;
      CHECK(counter.start(d, q) == S::Ok);
      CHECK(counter.stop(d) == S::Ok);
    }
    CHECK(counter.start(counter.domains(), single_config()) == S::NoDomain);
    counter.shutdown();
    CHECK(!counter.initialised());
    CHECK(model.violations().empty());
  }
  // A dead device.
  FakeNv50Pcounter dead(gt215);
  dead.set_dead(true);
  Nv50Pcounter pd;
  CHECK(pd.init(gt215, dead) == S::NoResponse && !pd.initialised());
  dead.set_dead(false);
  CHECK(pd.init(gt215, dead) == S::Ok && pd.start(0, single_config()) == S::Ok);
  dead.set_dead(true);
  CHECK(pd.read(0, &s) == S::NoResponse && pd.start(1, single_config()) == S::NoResponse && !pd.running(1));
  CHECK(pd.source_status(0, &bits) == S::NoResponse);
  // A chipset outside the family has no domains.
  Nv50Chip foreign = gt215;
  foreign.chipset = 0x40;
  CHECK(pd.init(foreign, dead) == S::NoDomain);
  for (S status : {S::Ok, S::BadArgument, S::NotSupported, S::NoDomain, S::NotConfigured, S::Busy, S::Stuck, S::NoResponse})
    CHECK(strcmp(nv50_pcounter_status_name(status), "unknown") != 0);
}

}  // namespace

int main() {
  domains();
  signal_tables();
  trailer();
  op_words();
  ctrl_words();
  single_mode();
  quad_mode();
  record_mode();
  record_refusals_and_fault();
  decoder();
  registers_and_dead();
  return nv50test::report("Nv50PcounterTest");
}
