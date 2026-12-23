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

// CRC capture of the NvEvo unit (DisplayEvo.md 12.15): capture point codes per class family, the output policy, the start and stop
// batches (golden words worked out from 12.15.1 and the companions) for 907d, 917d, c37d, c57d and ca7d, the notifier layouts and parser
// (both forms, truncated notifiers, bit flips in the status word), the DONE wait, and the continuous capture over two notifiers with the
// flip at the threshold, the drain of the old notifier and its reset, against a model of the engine writing entries.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCrc.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

bool list_is(const NvEvoMethodList& l, const std::vector<std::pair<uint32_t, uint32_t>>& want) {
  if (l.size() != want.size()) return false;
  for (uint32_t i = 0; i < l.size(); ++i)
    if (l.offsets()[i] != want[i].first || l.data()[i] != want[i].second) return false;
  return true;
}

NvEvoCrcPoint point(NvEvoCrcSource s, uint32_t i = 0) {
  NvEvoCrcPoint p;
  p.source = s;
  p.index = i;
  return p;
}

void codes() {
  uint32_t c = 0;
  const NvEvoChip gf = chip(0xd9);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::None), c) == NvEvoStatus::Ok && c == 0xfff);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Dac, 1), c) == NvEvoStatus::Ok && c == 0xff1);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Rg, 3), c) == NvEvoStatus::Ok && c == 0xffb);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Sor, 2), c) == NvEvoStatus::Ok && c == 0xf2f);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Sf, 2), c) == NvEvoStatus::Ok && c == 0xfaf);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Pior, 1), c) == NvEvoStatus::Ok && c == 0x1ff);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Dac, 4), c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Rg, 4), c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Sor, 8), c) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_crc_point_code(gf, point(NvEvoCrcSource::Pior, 4), c) == NvEvoStatus::BadArgument);
  const NvEvoChip gv = chip(0x140);
  CHECK(nv_evo_crc_point_code(gv, point(NvEvoCrcSource::None), c) == NvEvoStatus::Ok && c == 0);
  CHECK(nv_evo_crc_point_code(gv, point(NvEvoCrcSource::Sf, 5), c) == NvEvoStatus::Ok && c == 0x30);
  CHECK(nv_evo_crc_point_code(gv, point(NvEvoCrcSource::Sor, 7), c) == NvEvoStatus::Ok && c == 0x57);
  CHECK(nv_evo_crc_point_code(gv, point(NvEvoCrcSource::Pior, 3), c) == NvEvoStatus::Ok && c == 0x63);
  CHECK(nv_evo_crc_point_code(gv, point(NvEvoCrcSource::Rg, 0), c) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_crc_point_code(gv, point(NvEvoCrcSource::Dac, 0), c) == NvEvoStatus::Unsupported);
  const NvEvoChip tu = chip(0x162);
  CHECK(nv_evo_crc_point_code(tu, point(NvEvoCrcSource::Pior, 0), c) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_crc_point_code(tu, point(NvEvoCrcSource::Sor, 3), c) == NvEvoStatus::Ok && c == 0x53);
  CHECK(nv_evo_crc_point_code(chip(0x84), point(NvEvoCrcSource::Sor, 0), c) == NvEvoStatus::Unsupported);
  // Policy of 12.15.3 step 3.
  NvEvoCrcPoint p = nv_evo_crc_output_point(true, true, false, 1, 2);
  CHECK(p.source == NvEvoCrcSource::Pior && p.index == 1);
  p = nv_evo_crc_output_point(false, true, false, 1, 2);
  CHECK(p.source == NvEvoCrcSource::Sf && p.index == 2);
  p = nv_evo_crc_output_point(false, false, true, 1, 2);
  CHECK(p.source == NvEvoCrcSource::Dac && p.index == 1);
  p = nv_evo_crc_output_point(false, false, false, 3, 2);
  CHECK(p.source == NvEvoCrcSource::Sor && p.index == 3);
  CHECK(nv_evo_crc_default_channel(gf, 3) == 0 && nv_evo_crc_default_channel(gv, 3) == 12 && nv_evo_crc_default_channel(tu, 3) == 0x20 &&
        nv_evo_crc_default_channel(chip(0x1a2), 1) == 0x20);
}

void start_stop() {
  NvEvoMethodList l;
  NvEvoCrcStart s;
  // GF119 head 1, SOR 2, Linux's WIDE_PIPE_CRC: ctxdma first, then the control.
  s.head = 1;
  s.primary = point(NvEvoCrcSource::Sor, 2);
  s.notifier.ctxdma = nv_evo_handle_crc(1, 0);
  CHECK(nv_evo_crc_start(chip(0xd9), s, l) == NvEvoStatus::Ok && list_is(l, {{0x738, 0xfc000002u}, {0x730, 0xffff2f40u}}));
  l.clear();
  CHECK(nv_evo_crc_stop(chip(0xd9), 0, l) == NvEvoStatus::Ok && list_is(l, {{0x430, 0xffffff00u}, {0x438, 0}}));
  // GK104 (917d family), base channel, secondary RG, no wide pipe.
  l.clear();
  s.head = 3;
  s.channel = 1;
  s.wide_pipe = false;
  s.secondary = point(NvEvoCrcSource::Rg, 3);
  CHECK(nv_evo_crc_start(chip(0xe4), s, l) == NvEvoStatus::Ok && list_is(l, {{0xd38, 0xfc000002u}, {0xd30, 0xffbf2f01u}}));
  s.channel = 3;
  CHECK(nv_evo_crc_start(chip(0xe4), s, l) == NvEvoStatus::BadArgument && l.size() == 2);
  // GV100 head 2, SF, Linux's window head * 4.
  l.clear();
  NvEvoCrcStart v;
  v.head = 2;
  v.primary = point(NvEvoCrcSource::Sf, 2);
  v.notifier.ctxdma = nv_evo_handle_crc(2, 1);
  CHECK(nv_evo_crc_start(chip(0x140), v, l) == NvEvoStatus::Ok && list_is(l, {{0x2980, 0xfc000005u}, {0x2984, 0x00030008u}}));
  v.channel = 32;
  CHECK(nv_evo_crc_start(chip(0x140), v, l) == NvEvoStatus::BadArgument);
  l.clear();
  CHECK(nv_evo_crc_stop(chip(0x140), 2, l) == NvEvoStatus::Ok && list_is(l, {{0x2984, 0}, {0x2980, 0}}));
  // TU102 head 7: CORE, SOR 3 with secondary SF.
  l.clear();
  NvEvoCrcStart t;
  t.head = 7;
  t.primary = point(NvEvoCrcSource::Sor, 3);
  t.secondary = point(NvEvoCrcSource::Sf, 7);
  t.notifier.ctxdma = 0xfc00000eu;
  CHECK(nv_evo_crc_start(chip(0x162), t, l) == NvEvoStatus::Ok && list_is(l, {{0x3d80, 0xfc00000eu}, {0x3d84, 0x03053020u}}));
  t.channel = 31;
  l.clear();
  CHECK(nv_evo_crc_start(chip(0x162), t, l) == NvEvoStatus::Ok && l.data()[1] == 0x0305301fu);
  t.channel = 0x21;
  CHECK(nv_evo_crc_start(chip(0x162), t, l) == NvEvoStatus::BadArgument);
  // GB202 head 1: the notifier by address (HI, then LO with TARGET and ENABLE), the 0x800 head stride.
  l.clear();
  NvEvoCrcStart b;
  b.head = 1;
  b.primary = point(NvEvoCrcSource::Sor, 0);
  b.notifier.offset = 0x1234567000ull;
  b.notifier.target = surface_target::kVram;
  CHECK(nv_evo_crc_start(chip(0x1a2), b, l) == NvEvoStatus::Ok &&
        list_is(l, {{0x2950, 0x12u}, {0x2954, 0x34567005u}, {0x2984, 0x00050020u}}));
  l.clear();
  CHECK(nv_evo_crc_stop(chip(0x1a2), 1, l) == NvEvoStatus::Ok && list_is(l, {{0x2984, 0}, {0x2954, 0}}));
  b.notifier.offset = 0x1234567800ull;   // not 4 KiB aligned
  l.clear();
  CHECK(nv_evo_crc_start(chip(0x1a2), b, l) == NvEvoStatus::BadArgument && l.size() == 0);
  b.notifier.offset = 0x1000;
  b.notifier.target = 4;
  CHECK(nv_evo_crc_start(chip(0x1a2), b, l) == NvEvoStatus::BadArgument && l.size() == 0);
  // Refusals leave the list alone: no primary, a zero handle, a head past the class, no CRC on EVO1, a full list.
  NvEvoCrcStart bad = s;
  bad.channel = kNvEvoCrcDefaultChannel;
  bad.primary = point(NvEvoCrcSource::None);
  CHECK(nv_evo_crc_start(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  bad.primary = point(NvEvoCrcSource::Sor, 0);
  bad.notifier.ctxdma = 0;
  CHECK(nv_evo_crc_start(chip(0xd9), bad, l) == NvEvoStatus::BadArgument);
  bad.notifier.ctxdma = 1;
  bad.head = 4;
  CHECK(nv_evo_crc_start(chip(0xd9), bad, l) == NvEvoStatus::BadArgument && nv_evo_crc_stop(chip(0xd9), 4, l) == NvEvoStatus::BadArgument);
  bad.head = 0;
  CHECK(nv_evo_crc_start(chip(0x84), bad, l) == NvEvoStatus::Unsupported && nv_evo_crc_stop(chip(0x84), 0, l) == NvEvoStatus::Unsupported);
  CHECK(l.size() == 0);
  NvEvoMethodList full;
  for (uint32_t i = 0; i < NvEvoMethodList::kCapacity - 1; ++i) CHECK(full.add(0x80, i) == NvEvoStatus::Ok);
  CHECK(nv_evo_crc_start(chip(0xd9), bad, full) == NvEvoStatus::NoSpace && full.size() == NvEvoMethodList::kCapacity - 1);
  CHECK(nv_evo_crc_stop(chip(0xd9), 0, full) == NvEvoStatus::NoSpace);
}

void layouts_and_parser() {
  NvEvoCrcLayout e, n;
  CHECK(nv_evo_crc_layout(chip(0xd9), e) == NvEvoStatus::Ok && e.words == 1022 && e.bytes == 0x1000 && e.entries == 255 &&
        e.flip_threshold == 245 && e.overflow_mask == 0x3e);
  CHECK(nv_evo_crc_layout(chip(0x172), n) == NvEvoStatus::Ok && n.words == 16384 && n.bytes == 0x10000 && n.entries == 2047 &&
        n.flip_threshold == 2017 && n.overflow_mask == 0x7e);
  NvEvoCrcLayout none;
  CHECK(nv_evo_crc_layout(chip(0x50), none) == NvEvoStatus::Unsupported);
  const NvEvoCtxDma dma = nv_evo_crc_ctxdma(n, 0x200000);
  CHECK(dma.memory == NvEvoMemory::Vram && !dma.read_only && dma.start == 0x200000 && dma.limit == 0x20ffff);

  // 907d form: status DONE | PRIMARY_OVERFLOW, COUNT 3; entry 1: timestamp 0x12345, tag 0x9a, present interval met.
  std::vector<uint32_t> ev(e.words, 0);
  ev[0] = 0x03000011u;
  ev[2 + 4 * 1 + 0] = 0x49a12345u;
  ev[2 + 4 * 1 + 1] = 0;
  ev[2 + 4 * 1 + 2] = 0xdeadbeefu;
  ev[2 + 4 * 1 + 3] = 0x01020304u;
  NvEvoCrcStatus st;
  CHECK(nv_evo_crc_read_status(e, ArrayView<const uint32_t>(ev.data(), ev.size()), st) == NvEvoStatus::Ok && st.done && !st.overrun &&
        st.lost && st.count == 3);
  NvEvoCrcEntry en;
  bool written = false;
  CHECK(nv_evo_crc_read_entry(e, ArrayView<const uint32_t>(ev.data(), ev.size()), 1, en, written) == NvEvoStatus::Ok && written &&
        en.timestamp == 0x12345 && en.tag == 0x9a && en.present_interval_met && en.primary == 0xdeadbeefu && en.secondary == 0x01020304u);
  CHECK(nv_evo_crc_read_entry(e, ArrayView<const uint32_t>(ev.data(), ev.size()), 0, en, written) == NvEvoStatus::Ok && !written);
  CHECK(nv_evo_crc_read_entry(e, ArrayView<const uint32_t>(ev.data(), ev.size()), 255, en, written) == NvEvoStatus::BadArgument);
  // Truncated notifiers are refused.
  CHECK(nv_evo_crc_read_status(e, ArrayView<const uint32_t>(ev.data(), e.words - 1), st) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_crc_read_entry(e, ArrayView<const uint32_t>(ev.data(), e.words - 1), 0, en, written) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_crc_reset(e, ArrayView<uint32_t>(ev.data(), 10)) == NvEvoStatus::BadArgument);
  // Bit flips in the status word: each overflow bit alone marks a loss; DONE and COUNT stay their own.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    std::vector<uint32_t> f(e.words, 0);
    f[0] = 1u << bit;
    CHECK(nv_evo_crc_read_status(e, ArrayView<const uint32_t>(f.data(), f.size()), st) == NvEvoStatus::Ok);
    CHECK(st.done == (bit == 0) && st.overrun == (bit == 1) && st.lost == (bit >= 1 && bit <= 5) &&
          st.count == (bit >= 24 ? 1u << (bit - 24) : 0u));
  }
  // c37d form: COUNT 27:16, entries of 8 words from word 8.
  std::vector<uint32_t> nv(n.words, 0);
  nv[0] = 0x07ff0081u;   // DONE, EXPECT_BUFFER_COLLAPSE (not a loss), COUNT 2047
  const uint32_t at = 8 + 8 * 2046;
  nv[at + 0] = 0x81200000u;
  nv[at + 1] = 0x01001003u;
  nv[at + 3] = 0x11111111u, nv[at + 4] = 0x22222222u, nv[at + 5] = 0x33333333u, nv[at + 6] = 0x44444444u;
  CHECK(nv_evo_crc_read_status(n, ArrayView<const uint32_t>(nv.data(), nv.size()), st) == NvEvoStatus::Ok && st.done && !st.lost &&
        st.count == 2047);
  CHECK(nv_evo_crc_read_entry(n, ArrayView<const uint32_t>(nv.data(), nv.size()), 2046, en, written) == NvEvoStatus::Ok && written &&
        en.tag == 0x12 && en.present_interval_met && en.status1 == 0x01001003u && en.compositor == 0x11111111u && en.rg == 0x22222222u &&
        en.primary == 0x33333333u && en.secondary == 0x44444444u && en.timestamp == 0);
  for (uint32_t bit = 1; bit <= 7; ++bit) {
    std::vector<uint32_t> f(n.words, 0);
    f[0] = 1u << bit;
    CHECK(nv_evo_crc_read_status(n, ArrayView<const uint32_t>(f.data(), f.size()), st) == NvEvoStatus::Ok && st.lost == (bit <= 6));
  }
  // DONE wait: at once, or Timeout after 50 ms.
  FakeDriverTime time;
  CHECK(nv_evo_crc_wait_done(n, ArrayView<const uint32_t>(nv.data(), nv.size()), time) == NvEvoStatus::Ok);
  nv[0] = 0;
  CHECK(nv_evo_crc_wait_done(n, ArrayView<const uint32_t>(nv.data(), nv.size()), time) == NvEvoStatus::Timeout &&
        time.total_delay_us() >= kNvEvoCrcDoneTimeoutUs);
  CHECK(nv_evo_crc_reset(n, ArrayView<uint32_t>(nv.data(), nv.size())) == NvEvoStatus::Ok && nv[at + 5] == 0);
}

// The engine writing CRC entry `k` of a c37d-form notifier and counting it.
void engine_writes(std::vector<uint32_t>& notifier, uint32_t k, uint32_t primary) {
  notifier[8 + 8 * k + 5] = primary;
  notifier[0] = (notifier[0] & ~0x0fff0000u) | ((k + 1) << 16);
}

void continuous() {
  const NvEvoChip tu = chip(0x162);
  NvEvoCrcLayout n;
  CHECK(nv_evo_crc_layout(tu, n) == NvEvoStatus::Ok);
  std::vector<uint32_t> a(n.words, 0xffffffffu), b(n.words, 0xffffffffu);
  NvEvoSurfaceRef ra, rb;
  ra.ctxdma = nv_evo_handle_crc(3, 0);
  rb.ctxdma = nv_evo_handle_crc(3, 1);
  NvEvoCrcCapture cap(tu, 3);
  std::vector<uint32_t> small(10);
  CHECK(cap.init(ArrayView<uint32_t>(small.data(), small.size()), ra, ArrayView<uint32_t>(b.data(), b.size()), rb) == NvEvoStatus::BadArgument);
  NvEvoCrcEntry out[64];
  uint32_t got = 0;
  bool lost = false;
  CHECK(cap.read(ArrayView<NvEvoCrcEntry>(out, 64), got, lost) == NvEvoStatus::BadArgument);
  CHECK(cap.init(ArrayView<uint32_t>(a.data(), a.size()), ra, ArrayView<uint32_t>(b.data(), b.size()), rb) == NvEvoStatus::Ok);
  CHECK(a[0] == 0 && a[n.words - 1] == 0 && b[100] == 0);   // both zeroed
  NvEvoMethodList l;
  CHECK(cap.start(point(NvEvoCrcSource::Sor, 1), point(NvEvoCrcSource::None), kNvEvoCrcDefaultChannel, l) == NvEvoStatus::Ok &&
        list_is(l, {{0x2d80, 0xfc000006u}, {0x2d84, 0x00051020u}}));

  // Entries arrive; one is counted before its CRC word lands and is taken on the next read.
  uint32_t expect = 0;
  bool order_ok = true;
  for (uint32_t k = 0; k < 5; ++k) engine_writes(a, k, 0x1000 + k);
  a[0] = (a[0] & ~0x0fff0000u) | (6u << 16);   // entry 5 counted, not yet written
  CHECK(cap.read(ArrayView<NvEvoCrcEntry>(out, 64), got, lost) == NvEvoStatus::Ok && got == 5 && !lost);
  for (uint32_t i = 0; i < got; ++i) order_ok &= out[i].primary == 0x1000 + expect++;
  engine_writes(a, 5, 0x1005);
  CHECK(cap.read(ArrayView<NvEvoCrcEntry>(out, 64), got, lost) == NvEvoStatus::Ok && got == 1 && out[0].primary == 0x1005);
  ++expect;
  // Fill up to the threshold, reading in chunks of 64.
  CHECK(!cap.flip_due());
  for (uint32_t k = 6; k < n.flip_threshold; ++k) engine_writes(a, k, 0x1000 + k);
  CHECK(cap.flip_due());
  while (true) {
    CHECK(cap.read(ArrayView<NvEvoCrcEntry>(out, 64), got, lost) == NvEvoStatus::Ok);
    for (uint32_t i = 0; i < got; ++i) order_ok &= out[i].primary == 0x1000 + expect++;
    if (got < 64) break;
  }
  CHECK(order_ok && expect == n.flip_threshold);
  // The flip: detach, then the other notifier; two more entries land in the old one before the detach takes effect.
  NvEvoMethodList detach, attach;
  CHECK(cap.flip(detach, attach) == NvEvoStatus::Ok && list_is(detach, {{0x2d80, 0}}) && list_is(attach, {{0x2d80, 0xfc000007u}}));
  engine_writes(a, n.flip_threshold, 0x2000);
  engine_writes(a, n.flip_threshold + 1, 0x2001);
  // Too small an array: NoSpace, nothing switched, then the rest.
  CHECK(cap.flipped(ArrayView<NvEvoCrcEntry>(out, 1), got, lost) == NvEvoStatus::NoSpace && got == 1 && out[0].primary == 0x2000 &&
        cap.active_index() == 0);
  CHECK(cap.flipped(ArrayView<NvEvoCrcEntry>(out, 64), got, lost) == NvEvoStatus::Ok && got == 1 && out[0].primary == 0x2001);
  CHECK(cap.active_index() == 1 && a[0] == 0 && a[8 + 5] == 0 && !cap.flip_due());
  // The new notifier from entry 0; an overrun there is reported.
  engine_writes(b, 0, 0x3000);
  b[0] |= 0x2u;
  CHECK(cap.read(ArrayView<NvEvoCrcEntry>(out, 64), got, lost) == NvEvoStatus::Ok && got == 1 && out[0].primary == 0x3000 && lost);
  // The next flip goes back to notifier 0.
  detach.clear();
  attach.clear();
  CHECK(cap.flip(detach, attach) == NvEvoStatus::Ok && list_is(attach, {{0x2d80, 0xfc000006u}}));
  l.clear();
  CHECK(cap.stop(l) == NvEvoStatus::Ok && list_is(l, {{0x2d84, 0}, {0x2d80, 0}}));
}

}  // namespace

int main() {
  codes();
  start_stop();
  layouts_and_parser();
  continuous();
  if (g_failed) {
    printf("NvEvoCrcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoCrcTest: all passed\n");
  return 0;
}
