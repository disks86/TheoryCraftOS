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

// L3 parity (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 14): the interrupt procedure as an exact register sequence against a
// model whose GEN7_L3CDERRST1 valid bit is write-one-to-clear, every chip's slice set, dead devices, the remap table format (every
// truncated prefix and every single-bit flip of a table), the row policy, the generations that feed the context switch, the MMIO
// restore after a reset, Haswell's injection, and the remap state used from several threads at once.
#include <stdio.h>
#include <initializer_list>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Parity.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen7;
using drivertest::RegisterModel;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMisc = 0x9424, kErr0 = 0xb008, kErr1 = 0xb208, kScratch1 = 0xb038;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

void define_gt(RegisterModel& gt, uint32_t err0, uint32_t err1) {
  gt.define(kGtImr).reset_value(0xfffff7de);
  gt.define(kMisc).reset_value(0x5);
  gt.define(kErr0).reset_value(err0).write_one_to_clear(1u << 13);
  gt.define(kErr1).reset_value(err1).write_one_to_clear(1u << 13);
}

void test_bits() {
  CHECK(l3_parity_gt_bits(variant(0x0162)) == (1u << 5) && l3_parity_gt_bits(variant(0x0156)) == (1u << 5));
  CHECK(l3_parity_gt_bits(variant(0x0412)) == (1u << 5));
  CHECK(l3_parity_gt_bits(variant(0x0422)) == ((1u << 5) | (1u << 11)));
  CHECK(l3_parity_gt_bits(variant(0x0155)) == 0 && l3_parity_slices(variant(0x0155)) == 0);
  const L3ParityError e = decode_l3cderrst1(1, 0x01ffff00);
  CHECK(e.slice == 1 && e.valid && e.row == 2047 && e.bank == 3 && e.subbank == 7 && e.raw == 0x01ffff00);
  const L3ParityError f = decode_l3cderrst1(0, 0x00191500);
  CHECK(!f.valid && f.row == 100 && f.bank == 2 && f.subbank == 5);
}

void test_procedure() {
  // Haswell GT3, both slices.
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0x00193580, 0x01ffff00);
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0422), (1u << 5) | (1u << 11) | (1u << 0), &report) == MemStatus::Ok);
    CHECK(gt.wrote_exactly({{kGtImr, 0xfffffffe}, {kMisc, 0x4}, {kErr0, 0x2080}, {kErr1, 0x2080}, {kMisc, 0x5}, {kGtImr, 0xfffff7de}}));
    CHECK(gt.read_count(kMisc) == 2 && gt.read_count(kErr0) == 2 && gt.read_count(kErr1) == 2 && gt.read_count(kGtImr) == 2);
    CHECK(report.count == 2);
    CHECK(report.errors[0].slice == 0 && report.errors[0].valid && report.errors[0].row == 100 && report.errors[0].bank == 2 &&
          report.errors[0].subbank == 5);
    CHECK(report.errors[1].slice == 1 && report.errors[1].row == 2047 && report.errors[1].bank == 3 && report.errors[1].subbank == 7);
    CHECK((gt.peek(kErr0) & (1u << 13)) == 0 && (gt.peek(kErr0) & (1u << 7)) != 0);   // valid cleared, enable kept
    CHECK(gt.violations().empty());
  }
  // Only slice 0 fired.
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0x00193500, 0x01ffff00);
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0422), 1u << 5, &report) == MemStatus::Ok && report.count == 1);
    CHECK(gt.writes_to(kErr1).empty() && gt.read_count(kErr1) == 0);
  }
  // Ivy Bridge has one slice: bit 11 is not its parity bit.
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0x00193500, 0x01ffff00);
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0162), (1u << 5) | (1u << 11), &report) == MemStatus::Ok && report.count == 1);
    CHECK(gt.wrote_exactly({{kGtImr, 0xfffff7fe}, {kMisc, 0x4}, {kErr0, 0x2080}, {kMisc, 0x5}, {kGtImr, 0xfffff7de}}));
  }
  // Nothing of this chip's: no access at all.
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0, 0);
    L3ParityReport report;
    report.count = 7;
    CHECK(handle_l3_parity(gt, variant(0x0412), (1u << 11) | 1u, &report) == MemStatus::Ok && report.count == 0);
    CHECK(gt.accesses().empty());
  }
  // Bay Trail: none of it.
  {
    RegisterModel gt("gt", 0x200000);
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0155), 1u << 5, &report) == MemStatus::Unsupported && gt.accesses().empty());
  }
  // Dead devices, at each read.
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0x00193500, 0);
    gt.set_dead(true);
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0412), 1u << 5, &report) == MemStatus::Dead && gt.write_count() == 0);
  }
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0x00193500, 0);
    gt.define(kMisc).script({0xffffffff});
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0412), 1u << 5, &report) == MemStatus::Dead);
    CHECK(gt.wrote_exactly({{kGtImr, 0xfffff7fe}}));
  }
  {
    RegisterModel gt("gt", 0x200000);
    define_gt(gt, 0, 0);
    gt.define(kErr0).script({0xffffffff});
    L3ParityReport report;
    CHECK(handle_l3_parity(gt, variant(0x0412), 1u << 5, &report) == MemStatus::Dead);
    CHECK(gt.writes_to(kErr0).empty());
  }
}

void test_table() {
  uint32_t log[kL3LogDwords] = {};
  ArrayView<uint32_t> view(log);
  CHECK(l3_remap_add_row(view, 2, 5, 100) == MemStatus::Ok);
  CHECK(log[21] == (1u | (100u << 5)));
  CHECK(l3_remap_add_row(view, 2, 5, 100) == MemStatus::Ok && log[21] == (1u | (100u << 5)));    // already there
  CHECK(l3_remap_add_row(view, 2, 5, 2047) == MemStatus::Ok && log[21] == (1u | (100u << 5) | (1u << 16) | (2047u << 21)));
  CHECK(l3_remap_add_row(view, 2, 5, 7) == MemStatus::NoSpace);                                  // a third row
  CHECK(l3_remap_add_row(view, 0, 0, 0) == MemStatus::Ok && log[0] == 1u);                         // row 0 is a row
  CHECK(l3_remap_add_row(view, 3, 7, 1) == MemStatus::Ok && log[31] == (1u | (1u << 5)));
  CHECK(l3_remap_add_row(view, 4, 0, 1) == MemStatus::BadArgument);
  CHECK(l3_remap_add_row(view, 0, 8, 1) == MemStatus::BadArgument);
  CHECK(l3_remap_add_row(view, 0, 0, 2048) == MemStatus::BadArgument);
  CHECK(l3_remap_add_row(ArrayView<uint32_t>(log, 31), 0, 0, 1) == MemStatus::BadArgument);
  CHECK(l3_remap_check(ArrayView<const uint32_t>(log)) == MemStatus::Ok);
  // A stale row number without its valid bit is replaced, not merged.
  uint32_t stale[kL3LogDwords] = {};
  stale[3] = 0x7ffu << 5;
  CHECK(l3_remap_add_row(ArrayView<uint32_t>(stale), 0, 3, 9) == MemStatus::Ok && stale[3] == (1u | (9u << 5)));
  // Rules.
  uint32_t bad[kL3LogDwords] = {};
  bad[5] = 1u << 1;
  CHECK(l3_remap_check(ArrayView<const uint32_t>(bad)) == MemStatus::BadArgument);
  bad[5] = 1u << 20;
  CHECK(l3_remap_check(ArrayView<const uint32_t>(bad)) == MemStatus::BadArgument);
  bad[5] = 1u | (5u << 5) | (1u << 16) | (5u << 21);   // the same row twice
  CHECK(l3_remap_check(ArrayView<const uint32_t>(bad)) == MemStatus::BadArgument);
  CHECK(l3_remap_add_row(ArrayView<uint32_t>(bad), 0, 5, 6) == MemStatus::BadArgument);
  bad[5] = (5u << 5) | (1u << 16) | (5u << 21);        // only the second valid: not a duplicate
  CHECK(l3_remap_check(ArrayView<const uint32_t>(bad)) == MemStatus::Ok);
}

void test_parse() {
  uint32_t log[kL3LogDwords] = {};
  for (uint32_t i = 0; i < kL3LogDwords; ++i) log[i] = 1u | ((i * 37u) << 5) | (i % 3 == 0 ? (1u << 16) | ((i * 11u + 1u) << 21) : 0u);
  CHECK(l3_remap_check(ArrayView<const uint32_t>(log)) == MemStatus::Ok);
  uint8_t bytes[kL3RemapTableBytes];
  for (uint32_t i = 0; i < kL3LogDwords; ++i)
    for (uint32_t b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<uint8_t>(log[i] >> (8 * b));
  uint32_t out[kL3LogDwords] = {};
  CHECK(l3_remap_parse(ConstByteView(bytes, sizeof(bytes)), out) == MemStatus::Ok);
  for (uint32_t i = 0; i < kL3LogDwords; ++i) CHECK(out[i] == log[i]);
  // Every truncated prefix, and one byte too many.
  uint8_t longer[kL3RemapTableBytes + 1] = {};
  for (uint32_t n = 0; n < kL3RemapTableBytes; ++n) {
    uint32_t keep[kL3LogDwords] = {};
    keep[0] = 0x1234;
    CHECK(l3_remap_parse(ConstByteView(bytes, n), keep) == MemStatus::BadArgument && keep[0] == 0x1234);
  }
  CHECK(l3_remap_parse(ConstByteView(longer, sizeof(longer)), out) == MemStatus::BadArgument);
  // Every single-bit flip: a reserved bit or a duplicate is refused (and nothing is written), anything else is read back exactly.
  uint32_t refused = 0;
  for (uint32_t bit = 0; bit < kL3RemapTableBytes * 8; ++bit) {
    uint8_t flipped[kL3RemapTableBytes];
    for (uint32_t i = 0; i < kL3RemapTableBytes; ++i) flipped[i] = bytes[i];
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    uint32_t expected[kL3LogDwords];
    for (uint32_t i = 0; i < kL3LogDwords; ++i) expected[i] = log[i];
    expected[bit / 32] ^= 1u << (bit % 32);
    const bool reserved = ((1u << (bit % 32)) & kRemapReserved) != 0;
    const uint32_t d = expected[bit / 32];
    const bool duplicate = (d & 1) && (d & (1u << 16)) && ((d >> 5) & 0x7ff) == ((d >> 21) & 0x7ff);
    uint32_t got[kL3LogDwords] = {};
    got[0] = 0xdead;
    const MemStatus s = l3_remap_parse(ConstByteView(flipped, sizeof(flipped)), got);
    if (reserved || duplicate) {
      CHECK(s == MemStatus::BadArgument && got[0] == 0xdead);
      ++refused;
    } else {
      CHECK(s == MemStatus::Ok);
      for (uint32_t i = 0; i < kL3LogDwords; ++i) CHECK(got[i] == expected[i]);
    }
  }
  CHECK(refused >= 32 * 8);
}

void test_remap_state() {
  const Gen7Variant gt3 = variant(0x0422);
  IntelGen7L3Remap remap(gt3);
  L3RemapSlice out[kL3MaxSlices];
  uint64_t now = 99;
  CHECK(remap.pending(0, out, &now) == 0 && now == 0);
  // A reported error becomes an entry of its slice; the next switch of every context loads that slice.
  CHECK(remap.add_error(decode_l3cderrst1(1, 0x00193500 | (1u << 13))) == MemStatus::Ok);
  CHECK(remap.generation() == 1);
  CHECK(remap.pending(0, out, &now) == 1 && now == 1 && out[0].slice == 1 && out[0].log[21] == (1u | (100u << 5)));
  CHECK(remap.pending(1, out, &now) == 0 && now == 1);
  // The same error again changes nothing (no new generation); an invalid report is refused.
  CHECK(remap.add_error(decode_l3cderrst1(1, 0x00193500 | (1u << 13))) == MemStatus::Ok && remap.generation() == 1);
  CHECK(remap.add_error(decode_l3cderrst1(1, 0x00191500)) == MemStatus::BadArgument);   // valid bit clear
  CHECK(remap.add_error(decode_l3cderrst1(2, 0x00193500 | (1u << 13))) == MemStatus::BadArgument);
  // A third row in one bank and sub-bank cannot be remapped.
  CHECK(remap.add_error(decode_l3cderrst1(1, (101u << 14) | (2u << 11) | (5u << 8) | (1u << 13))) == MemStatus::Ok);
  CHECK(remap.add_error(decode_l3cderrst1(1, (102u << 14) | (2u << 11) | (5u << 8) | (1u << 13))) == MemStatus::NoSpace);
  CHECK(remap.generation() == 2);
  // An administrator's table for slice 0.
  uint32_t table[kL3LogDwords] = {};
  table[0] = 1u | (5u << 5);
  CHECK(remap.set_table(0, ArrayView<const uint32_t>(table)) == MemStatus::Ok && remap.generation() == 3);
  CHECK(remap.pending(2, out, &now) == 1 && out[0].slice == 0 && now == 3);
  CHECK(remap.pending(0, out, &now) == 2 && out[0].slice == 0 && out[1].slice == 1);
  table[0] = 1u << 2;
  CHECK(remap.set_table(0, ArrayView<const uint32_t>(table)) == MemStatus::BadArgument && remap.generation() == 3);
  CHECK(remap.set_table(2, ArrayView<const uint32_t>(table)) == MemStatus::BadArgument);
  uint32_t copy[kL3LogDwords];
  CHECK(remap.table(0, copy) && copy[0] == (1u | (5u << 5)) && !remap.table(2, copy));

  // The pending slices are what switch_context loads: one MI_LOAD_REGISTER_IMM of 32 registers per slice.
  uint32_t ring[256] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  IntelGen7Commands commands(gt3, 0x1000);
  ContextSwitch c;
  c.image = 0x20000;
  const uint32_t n = remap.pending(0, out, &now);
  c.l3_remap = ArrayView<const L3RemapSlice>(out, n);
  CHECK(commands.switch_context(w, c) == MemStatus::Ok);
  bool found0 = false, found1 = false;
  for (uint64_t i = 0; i + 2 < w.count(); ++i) {
    if (ring[i] == 0xb070 && ring[i + 1] == (1u | (5u << 5))) found0 = true;
    if (ring[i] == 0xb270 + 21 * 4 && ring[i + 1] == (1u | (100u << 5) | (1u << 16) | (101u << 21))) found1 = true;
  }
  CHECK(found0 && found1);

  // Restore after a reset: every slice with an entry, by MMIO.
  RegisterModel gt("gt", 0x200000);
  CHECK(remap.restore(gt, gt3) == MemStatus::Ok);
  CHECK(gt.write_count() == 64 && gt.peek(0xb070) == (1u | (5u << 5)) && gt.peek(0xb270 + 21 * 4) != 0);
  IntelGen7L3Remap empty(variant(0x0162));
  RegisterModel gt2("gt", 0x200000);
  CHECK(empty.restore(gt2, variant(0x0162)) == MemStatus::Ok && gt2.write_count() == 0);
  L3RemapSlice slice1;
  slice1.slice = 1;
  CHECK(write_l3_remap(gt2, variant(0x0162), slice1) == MemStatus::BadArgument && gt2.write_count() == 0);
  slice1.slice = 0;
  CHECK(write_l3_remap(gt2, variant(0x0162), slice1) == MemStatus::Ok && gt2.write_count() == 32 && gt2.writes()[31].offset == 0xb0ec);

  // Bay Trail has none of it.
  IntelGen7L3Remap byt(variant(0x0155));
  CHECK(byt.add_error(decode_l3cderrst1(0, 1u << 13)) == MemStatus::Unsupported);
  CHECK(byt.set_table(0, ArrayView<const uint32_t>(copy)) == MemStatus::Unsupported);
  CHECK(byt.restore(gt2, variant(0x0155)) == MemStatus::Unsupported);
  CHECK(byt.pending(0, out, &now) == 0);
  CHECK(write_l3_remap(gt2, variant(0x0155), slice1) == MemStatus::Unsupported);
}

void test_injection() {
  RegisterModel gt("gt", 0x200000);
  gt.define(kScratch1).reset_value(1u << 27);
  CHECK(inject_l3_parity(gt, variant(0x0412), 0, 2, 5, 100, false) == MemStatus::Ok);
  CHECK(gt.peek(kScratch1) == ((1u << 27) | 1u | (2u << 2) | (5u << 4) | (100u << 7)));
  CHECK(inject_l3_parity(gt, variant(0x0422), 1, 0, 7, 2047, true) == MemStatus::Ok);
  CHECK(gt.peek(kScratch1) == ((1u << 27) | 1u | (1u << 1) | (7u << 4) | (2047u << 7) | (1u << 28)));
  const uint64_t writes = gt.write_count();
  CHECK(inject_l3_parity(gt, variant(0x0412), 0, 3, 0, 0, false) == MemStatus::BadArgument);   // bank 3 cannot be injected
  CHECK(inject_l3_parity(gt, variant(0x0412), 1, 0, 0, 0, false) == MemStatus::BadArgument);   // GT2 has one slice
  CHECK(inject_l3_parity(gt, variant(0x0412), 0, 0, 8, 0, false) == MemStatus::BadArgument);
  CHECK(inject_l3_parity(gt, variant(0x0412), 0, 0, 0, 2048, false) == MemStatus::BadArgument);
  CHECK(inject_l3_parity(gt, variant(0x0162), 0, 0, 0, 0, false) == MemStatus::Unsupported);
  CHECK(inject_l3_parity(gt, variant(0x0155), 0, 0, 0, 0, false) == MemStatus::Unsupported);
  CHECK(gt.write_count() == writes);
  gt.set_dead(true);
  CHECK(inject_l3_parity(gt, variant(0x0412), 0, 0, 0, 0, false) == MemStatus::Dead && gt.write_count() == writes);
}

// Several threads report errors while others take the pending slices for their context switches.
void test_threads() {
  IntelGen7L3Remap remap(variant(0x0422));
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t)
    threads.emplace_back([&remap, t] {
      for (uint32_t i = 0; i < 64; ++i) {
        const uint32_t bank = i % 4, sub = (i / 4) % 8, row = 1 + t * 2 + (i / 32);
        const uint32_t raw = (1u << 13) | (row << 14) | (bank << 11) | (sub << 8);
        const MemStatus s = remap.add_error(decode_l3cderrst1(t % 2, raw));
        if (s != MemStatus::Ok && s != MemStatus::NoSpace) printf("unexpected status\n");
      }
    });
  for (uint32_t t = 0; t < 2; ++t)
    threads.emplace_back([&remap] {
      uint64_t loaded = 0;
      L3RemapSlice out[kL3MaxSlices];
      for (uint32_t i = 0; i < 2000; ++i) {
        uint64_t now = 0;
        const uint32_t n = remap.pending(loaded, out, &now);
        for (uint32_t k = 0; k < n; ++k)
          if (l3_remap_check(ArrayView<const uint32_t>(out[k].log)) != MemStatus::Ok) printf("torn table\n");
        if (now < loaded) printf("generation went back\n");
        loaded = now;
      }
    });
  for (std::thread& t : threads) t.join();
  // Each slice got rows from two threads: every dword holds exactly two rows.
  for (uint32_t slice = 0; slice < 2; ++slice) {
    uint32_t log[kL3LogDwords];
    CHECK(remap.table(slice, log));
    for (uint32_t d : log) CHECK((d & 1u) && (d & (1u << 16)));
  }
}

}  // namespace

int main() {
  test_bits();
  test_procedure();
  test_table();
  test_parse();
  test_remap_state();
  test_injection();
  test_threads();
  if (g_failed) {
    printf("IntelGen7ParityTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ParityTest: all passed\n");
  return 0;
}
