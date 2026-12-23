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

// The L2 cache of the Maxwell/Pascal unit against sections 5.6, 7.5, 9.3, 11.5 and 14.1 of docs/Hardware/Nvidia/MaxwellPascal.md: LTC
// counts per scheme, tag store sizing and base, the per-chip init writes, CBC clears in chunks with per-slice waits, cache maintenance,
// the interrupt, the ZBC tables, and the failure paths (bad counts, dead device, PRI errors, timeouts, bad indices).
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using nvmaxtest::chip;

namespace {

constexpr uint32_t cbc_param(uint32_t slices, uint32_t line_shift, uint32_t comptags) { return slices << 28 | line_shift << 24 | comptags; }

void test_probe_gm107() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kTopFbpCount, 4);
  bar0.poke(reg::kFuseFbpaDisable, 0xfffffff4);   // FBP 2 disabled (bits above the count do not matter)
  bar0.poke(reg::kLtcCbcParam, cbc_param(2, 1, 0x20));
  bar0.poke(reg::kLtcTstgInfo1, 0x00020080);
  NvMaxwellLtcInfo ltc;
  CHECK(nvmaxwell_ltc_probe(chip(0x117), bar0, &ltc) == NvMaxwellStatus::Ok);
  CHECK_EQ(ltc.ltc_count, 3u);
  CHECK_EQ(ltc.slices_per_ltc, 2u);
  CHECK_EQ(ltc.comptags_per_line, 0x20u);
  CHECK_EQ(ltc.cache_line_bytes, 1024u);
  CHECK_EQ(ltc.gobs_per_line_per_slice, 0u);
  CHECK_EQ(ltc.slice_size_kib, 0x80u);
  CHECK_EQ(ltc.slice_count(), 6u);
  CHECK_EQ(bar0.read_count(reg::kRingEnumLtc), 0u);
}

void test_probe_gm200_pascal() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kRingEnumLtc, 0xffffffe6);   // bits 4:0 = 6
  bar0.poke(reg::kLtcCbcParam, cbc_param(4, 0, 0x40));
  bar0.poke(reg::kLtcCbcParam2, 0xffff0010);
  NvMaxwellLtcInfo ltc;
  CHECK(nvmaxwell_ltc_probe(chip(0x134), bar0, &ltc) == NvMaxwellStatus::Ok);
  CHECK_EQ(ltc.ltc_count, 6u);
  CHECK_EQ(ltc.slices_per_ltc, 4u);
  CHECK_EQ(ltc.cache_line_bytes, 512u);
  CHECK_EQ(ltc.gobs_per_line_per_slice, 0x10u);

  CHECK(nvmaxwell_ltc_probe(chip(0x124), bar0, &ltc) == NvMaxwellStatus::Ok);
  CHECK_EQ(ltc.gobs_per_line_per_slice, 0u);   // CBC_PARAM2 is Pascal only
  CHECK_EQ(bar0.read_count(reg::kLtcCbcParam2), 1u);
}

void test_probe_failures() {
  NvMaxwellLtcInfo ltc;
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_ltc_probe(chip(0x117), dead, &ltc) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_ltc_probe(chip(0x124), dead, &ltc) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_ltc_probe(chip(0x124), dead, nullptr) == NvMaxwellStatus::BadArgument);

  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kLtcCbcParam, cbc_param(2, 0, 1));
  CHECK(nvmaxwell_ltc_probe(chip(0x124), bar0, &ltc) == NvMaxwellStatus::BadTopology);   // no LTC
  bar0.poke(reg::kRingEnumLtc, 17);
  CHECK(nvmaxwell_ltc_probe(chip(0x124), bar0, &ltc) == NvMaxwellStatus::BadTopology);   // more than fit the LTC windows
  bar0.poke(reg::kRingEnumLtc, 4);
  bar0.poke(reg::kLtcCbcParam, cbc_param(0, 0, 1));
  CHECK(nvmaxwell_ltc_probe(chip(0x124), bar0, &ltc) == NvMaxwellStatus::BadTopology);   // no slices
  bar0.poke(reg::kLtcCbcParam, 0xbadf1100);
  CHECK(nvmaxwell_ltc_probe(chip(0x124), bar0, &ltc) == NvMaxwellStatus::PrivError);

  nvmaxtest::Bar0 fbp;
  fbp.poke(reg::kTopFbpCount, 0);
  CHECK(nvmaxwell_ltc_probe(chip(0x117), fbp, &ltc) == NvMaxwellStatus::BadTopology);
  fbp.poke(reg::kTopFbpCount, 33);
  CHECK(nvmaxwell_ltc_probe(chip(0x117), fbp, &ltc) == NvMaxwellStatus::BadTopology);
  fbp.poke(reg::kTopFbpCount, 2);
  fbp.poke(reg::kFuseFbpaDisable, 0x3);   // every FBP disabled
  CHECK(nvmaxwell_ltc_probe(chip(0x117), fbp, &ltc) == NvMaxwellStatus::BadTopology);
}

NvMaxwellLtcInfo info(uint32_t ltcs, uint32_t slices, uint32_t gobs = 0, uint32_t line = 512) {
  NvMaxwellLtcInfo ltc;
  ltc.ltc_count = ltcs;
  ltc.slices_per_ltc = slices;
  ltc.gobs_per_line_per_slice = gobs;
  ltc.cache_line_bytes = line;
  return ltc;
}

void test_tag_plan_maxwell() {
  // 2 GiB, 2 LTCs, 17-bit limit: (2 GiB >> 17) / 4 = 4096 lines; align 0x1000, margin 0x6000.
  NvMaxwellTagPlan plan;
  CHECK(nvmaxwell_tag_plan(chip(0x117), info(2, 2), 2ull << 30, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.tag_lines, 4096u);
  CHECK_EQ(plan.base_align, 0x1000u);
  CHECK_EQ(plan.margin, 0x6000u);
  CHECK_EQ(plan.size_bytes, 64ull * 0x6000 + 0x6000 + 0x1000);
  CHECK_EQ(plan.alignment, 0x1000u);
  uint32_t base = 0;
  CHECK(nvmaxwell_tag_base(plan, 0x7f000000, &base) == NvMaxwellStatus::Ok);
  CHECK_EQ(base, (0x7f000000u + 0x6000u) / 0x1000u);
  CHECK(nvmaxwell_tag_base(plan, 0x7f000800, &base) == NvMaxwellStatus::Ok);   // rounded up
  CHECK_EQ(base, (0x7f000800u + 0x6000u + 0xfffu) / 0x1000u);

  // 16 LTCs: align 0x8000 is larger than 0x6000 and becomes the margin.
  CHECK(nvmaxwell_tag_plan(chip(0x120), info(16, 2), 12ull << 30, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.margin, 0x8000u);
  CHECK_EQ(plan.tag_lines, 24576u);

  // The 16/17-bit limits (0x100c80 bit 12), and rounding up to 64.
  CHECK(nvmaxwell_tag_plan(chip(0x124), info(4, 2), 1ull << 40, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.tag_lines, 1u << 17);
  CHECK(nvmaxwell_tag_plan(chip(0x124), info(4, 2), 1ull << 40, 1u << 12, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.tag_lines, 1u << 16);
  CHECK(nvmaxwell_tag_plan(chip(0x12b), info(1, 2), 130ull << 17 << 2, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.tag_lines, 192u);

  // Too little memory for one line, bad counts, no output, an address whose base does not fit 32 bits.
  CHECK(nvmaxwell_tag_plan(chip(0x117), info(2, 2), 1u << 18, 0, &plan) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_plan(chip(0x117), info(0, 2), 1ull << 30, 0, &plan) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_plan(chip(0x117), info(2, 17), 1ull << 30, 0, &plan) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_plan(chip(0x117), info(2, 2), 1ull << 30, 0, nullptr) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_plan(chip(0x117), info(1, 1), 1ull << 30, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_tag_base(plan, 1ull << 50, &base) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_base(plan, ~uint64_t{0}, &base) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_base(plan, 0, nullptr) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_tag_base(NvMaxwellTagPlan{}, 0, &base) == NvMaxwellStatus::BadArgument);
}

void test_tag_plan_pascal() {
  // GP10B, 4 GiB to cover: 65536 lines; 2 slices, 1 LTC, 4 GOBs per line per slice, 512-byte lines.
  NvMaxwellTagPlan plan;
  CHECK(nvmaxwell_tag_plan(chip(0x13b), info(1, 2, 4, 512), 4ull << 30, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.tag_lines, 65536u);
  const uint64_t backing = (65536ull * 4 + 511) / 512 * 512 * 2 * 1;
  const uint64_t with_align = (backing + 0xfff) / 0x1000 * 0x1000 + 0x800;
  CHECK_EQ(plan.size_bytes, (with_align + 0xffff) / 0x10000 * 0x10000);
  CHECK_EQ(plan.margin, 0u);
  uint32_t base = 0;
  CHECK(nvmaxwell_tag_base(plan, 0x80000801, &base) == NvMaxwellStatus::Ok);
  CHECK_EQ(base, (0x80000801u + 0x7ffu) / 0x800u);
  // The 18-bit cap.
  CHECK(nvmaxwell_tag_plan(chip(0x13b), info(1, 2, 4, 512), 64ull << 30, 0, &plan) == NvMaxwellStatus::Ok);
  CHECK_EQ(plan.tag_lines, kMaxTagLine);
  CHECK(nvmaxwell_tag_plan(chip(0x13b), info(1, 2, 0, 512), 4ull << 30, 0, &plan) == NvMaxwellStatus::BadTopology);
  CHECK(nvmaxwell_tag_plan(chip(0x13b), info(1, 2, 4, 512), 1u << 19, 0, &plan) == NvMaxwellStatus::BadArgument);
  // The Pascal dGPUs: no known base rule.
  for (uint16_t chipset : {0x130, 0x132, 0x134, 0x136, 0x137, 0x138})
    CHECK(nvmaxwell_tag_plan(chip(chipset), info(4, 2, 4, 512), 4ull << 30, 0, &plan) == NvMaxwellStatus::Unsupported);
}

void test_init() {
  FakeDriverTime time;
  const uint32_t base = 0x7f006;
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(reg::kFbMmuCtrl, 0);       // 128 KiB big pages
    bar0.poke(reg::kLtcBigPage, 0x1);
    CHECK(nvmaxwell_ltc_init(chip(0x117), bar0, time, info(3, 2), &base, 0) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x17e27c, 3}, {0x17e278, base}, {0x17e264, 0x3}}));
    bar0.clear_log();
    bar0.poke(reg::kFbMmuCtrl, 1);       // 64 KiB big pages
    CHECK(nvmaxwell_ltc_init(chip(0x118), bar0, time, info(3, 2), nullptr, 0) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x17e27c, 3}, {0x17e264, 0x1}}));
  }
  for (uint16_t chipset : {0x120, 0x124, 0x126, 0x12b}) {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_ltc_init(chip(chipset), bar0, time, info(4, 2), &base, 0) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x17e278, base}}));
  }
  for (uint16_t chipset : {0x130, 0x132, 0x134, 0x136, 0x137, 0x138}) {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_ltc_init(chip(chipset), bar0, time, info(4, 2), nullptr, 0) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.accesses().size(), 0u);
    CHECK(nvmaxwell_ltc_init(chip(chipset), bar0, time, info(4, 2), &base, 0) == NvMaxwellStatus::Unsupported);
  }
  {
    nvmaxtest::Bar0 bar0;
    bar0.define(reg::kLtcCbcCtrl1).self_clearing(0x7);
    for (uint32_t s = 0; s < 2; ++s) bar0.poke(reg::ltc_slice(reg::kLtcSliceCbcStatus, 0, s), 0);
    CHECK(nvmaxwell_ltc_init(chip(0x13b), bar0, time, info(1, 2), &base, 0x13) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x17e27c, 1}, {0x17e000, 1}, {0x100800, 1}, {0x160000, 0x4c}, {0x17e278, base}, {0x17e26c, 0x2}}));
    CHECK_EQ(bar0.read_count(0x14046c), 1u);
    CHECK_EQ(bar0.read_count(0x14066c), 1u);
  }
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_ltc_init(chip(0x117), dead, time, info(1, 1), nullptr, 0) == NvMaxwellStatus::DeviceLost);
}

void test_cbc_clear() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  const NvMaxwellLtcInfo ltc = info(2, 2);
  // Each slice reports busy for one read after every command.
  for (uint32_t c = 0; c < 2; ++c)
    for (uint32_t s = 0; s < 2; ++s) {
      const uint32_t offset = reg::ltc_slice(reg::kLtcSliceCbcStatus, c, s);
      CHECK_EQ(offset, 0x14046cu + 0x2000 * c + 0x200 * s);
      bar0.define(offset);
    }
  bar0.define(reg::kLtcCbcCtrl1).on_write([&](uint64_t v) {
    for (uint32_t c = 0; c < 2; ++c)
      for (uint32_t s = 0; s < 2; ++s) bar0.define(reg::ltc_slice(reg::kLtcSliceCbcStatus, c, s)).script({v & 0x7});
  });
  // 0 .. 40000: three chunks (16384 + 16384 + 7233).
  CHECK(nvmaxwell_cbc_clear(bar0, time, ltc, 0, 40000) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_in_order({{0x17e270, 0}, {0x17e274, 16383}, {0x17e26c, 0x4}, {0x17e270, 16384}, {0x17e274, 32767}, {0x17e26c, 0x4},
                             {0x17e270, 32768}, {0x17e274, 40000}, {0x17e26c, 0x4}}));
  CHECK_EQ(bar0.writes_to(0x17e26c).size(), 3u);
  CHECK_EQ(bar0.read_count(0x14246c), 6u);   // LTC 1 slice 0: busy then idle, per chunk
  // A single line, and the last line of the field.
  bar0.clear_log();
  CHECK(nvmaxwell_cbc_clear(bar0, time, ltc, kMaxTagLine, kMaxTagLine) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_in_order({{0x17e270, kMaxTagLine}, {0x17e274, kMaxTagLine}}));
  CHECK_EQ(bar0.writes_to(0x17e26c).size(), 1u);
  // Exactly one chunk.
  bar0.clear_log();
  CHECK(nvmaxwell_cbc_clear(bar0, time, ltc, 100, 100 + kCbcClearChunk - 1) == NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.writes_to(0x17e26c).size(), 1u);

  CHECK(nvmaxwell_cbc_clear(bar0, time, ltc, 5, 4) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_cbc_clear(bar0, time, ltc, 0, kMaxTagLine + 1) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_cbc_clear(bar0, time, info(0, 2), 0, 1) == NvMaxwellStatus::BadArgument);
}

void test_cbc_timeout_and_dead() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(reg::ltc_slice(reg::kLtcSliceCbcStatus, 1, 0), 0x4);   // one slice never finishes
  CHECK(nvmaxwell_cbc_clear(bar0, time, info(2, 1), 0, 10) == NvMaxwellStatus::Timeout);
  CHECK(time.total_delay_us() >= 2'000'000u);
  CHECK(time.total_delay_us() < 2'100'000u);

  nvmaxtest::Bar0 pri;
  pri.poke(reg::ltc_slice(reg::kLtcSliceCbcStatus, 0, 1), 0xbadf1300);
  FakeDriverTime t2;
  CHECK(nvmaxwell_cbc_invalidate(pri, t2, info(1, 2)) == NvMaxwellStatus::PrivError);
  CHECK_EQ(t2.total_delay_us(), 0u);

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_cbc_clean(dead, t2, info(1, 2)) == NvMaxwellStatus::DeviceLost);
}

void test_maintenance() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  // Writing 1 starts the operation; the register reads busy once, then 0.
  for (uint32_t offset : {reg::kFlush, reg::kL2Invalidate, reg::kL2FlushDirty})
    bar0.define(offset).on_write([&bar0, offset](uint64_t) {
      bar0.poke(offset, 0);
      bar0.define(offset).script({0x3});
    });
  CHECK(nvmaxwell_host_flush(bar0, time) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_l2_invalidate(bar0, time) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_l2_flush(bar0, time) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x070000, 1}, {0x070004, 1}, {0x070010, 1}}));

  nvmaxtest::Bar0 stuck;
  stuck.define(reg::kL2FlushDirty).on_read([](uint64_t) { return uint64_t{1}; });
  FakeDriverTime t2;
  CHECK(nvmaxwell_l2_flush(stuck, t2) == NvMaxwellStatus::Timeout);
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_host_flush(dead, t2) == NvMaxwellStatus::DeviceLost);
}

void test_interrupt() {
  nvmaxtest::Bar0 bar0;
  const NvMaxwellLtcInfo ltc = info(3, 2);
  bar0.poke(reg::kPmcIntrLtcMaxwell, 0x5 | 0x100);   // LTC 0 and 2, and a bit past the LTC count
  const uint32_t s00 = reg::ltc_slice(reg::kLtcSliceIntr, 0, 0), s01 = reg::ltc_slice(reg::kLtcSliceIntr, 0, 1);
  const uint32_t s21 = reg::ltc_slice(reg::kLtcSliceIntr, 2, 1), s10 = reg::ltc_slice(reg::kLtcSliceIntr, 1, 0);
  bar0.poke(s00, kLtcEvictedCb | kLtcEccSecError);
  bar0.poke(s01, 0);
  bar0.poke(s21, 0x00018000 | kLtcIllegalAtomic);   // an unnamed cause and bits above 15
  bar0.poke(s10, kLtcDebug);                        // LTC 1 is not pending: not touched
  NvMaxwellLtcIntrReport r;
  CHECK(nvmaxwell_ltc_intr(chip(0x124), bar0, ltc, &r) == NvMaxwellStatus::Ok);
  CHECK_EQ(r.pending, 0x105u);
  CHECK_EQ(r.unknown_ltcs, 0x100u);
  CHECK_EQ(r.event_count, 2u);
  CHECK(r.events[0].ltc == 0 && r.events[0].slice == 0);
  CHECK_EQ(r.events[0].causes(), uint32_t{kLtcEvictedCb | kLtcEccSecError});
  CHECK(r.events[1].ltc == 2 && r.events[1].slice == 1);
  CHECK_EQ(r.events[1].unknown_causes(), 0x8000u);
  CHECK(bar0.wrote_exactly({{s00, kLtcEvictedCb | kLtcEccSecError}, {s21, 0x00018000 | kLtcIllegalAtomic}}));
  CHECK_EQ(bar0.read_count(s10), 0u);
  CHECK(nvmaxwell_ltc_cause_name(kLtcEccDedError) != nullptr);
  CHECK(nvmaxwell_ltc_cause_name(0x80) == nullptr);
  CHECK(nvmaxwell_ltc_cause_name(0x8000) == nullptr);

  // Pascal reads its LTC mask at 0x1c0.
  nvmaxtest::Bar0 p;
  p.poke(reg::kPmcIntrLtcPascal, 0x1);
  p.poke(s00, kLtcIdleErrorIq);
  CHECK(nvmaxwell_ltc_intr(chip(0x132), p, ltc, nullptr) == NvMaxwellStatus::Ok);
  CHECK_EQ(p.read_count(reg::kPmcIntrLtcMaxwell), 0u);
  CHECK(p.wrote_exactly({{s00, kLtcIdleErrorIq}}));

  // More slices than the report holds: every one is still cleared.
  nvmaxtest::Bar0 many;
  const NvMaxwellLtcInfo big = info(16, 4);
  many.poke(reg::kPmcIntrLtcMaxwell, 0xffff);
  for (uint32_t c = 0; c < 16; ++c)
    for (uint32_t s = 0; s < 4; ++s) many.poke(reg::ltc_slice(reg::kLtcSliceIntr, c, s), 1);
  CHECK(nvmaxwell_ltc_intr(chip(0x120), many, big, &r) == NvMaxwellStatus::Ok);
  CHECK_EQ(r.event_count, NvMaxwellLtcIntrReport::kMaxEvents);
  CHECK(r.events_truncated);
  CHECK_EQ(many.write_count(), 64u);

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_ltc_intr(chip(0x120), dead, ltc, &r) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_ltc_intr(chip(0x120), bar0, info(17, 1), &r) == NvMaxwellStatus::BadArgument);
}

void test_zbc() {
  nvmaxtest::Bar0 bar0;
  const uint32_t ds[4] = {0x11, 0x22, 0x33, 0x44};
  CHECK(nvmaxwell_ltc_zbc_color(bar0, 1, ds) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_ltc_zbc_depth(bar0, 15, 0x3f800000) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_ltc_zbc_stencil(chip(0x132), bar0, 7, 0xff) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_ltc_zbc_stencil(chip(0x13b), bar0, 2, 0x1) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x17e338, 1}, {0x17e33c, 0x11}, {0x17e340, 0x22}, {0x17e344, 0x33}, {0x17e348, 0x44},
                            {0x17e338, 15}, {0x17e34c, 0x3f800000}, {0x17e338, 7}, {0x17e204, 0xff}, {0x17e338, 2}, {0x17e204, 0x1}}));
  bar0.clear_log();
  CHECK(nvmaxwell_ltc_zbc_color(bar0, 0, ds) == NvMaxwellStatus::BadArgument);   // index 0 is reserved
  CHECK(nvmaxwell_ltc_zbc_depth(bar0, 16, 0) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_ltc_zbc_stencil(chip(0x132), bar0, 0, 0) == NvMaxwellStatus::BadArgument);
  for (uint16_t chipset : {0x117, 0x120, 0x12b, 0x130})
    CHECK(nvmaxwell_ltc_zbc_stencil(chip(chipset), bar0, 1, 0) == NvMaxwellStatus::Unsupported);
  CHECK_EQ(bar0.write_count(), 0u);
}

}  // namespace

int main() {
  test_probe_gm107();
  test_probe_gm200_pascal();
  test_probe_failures();
  test_tag_plan_maxwell();
  test_tag_plan_pascal();
  test_init();
  test_cbc_clear();
  test_cbc_timeout_and_dead();
  test_maintenance();
  test_interrupt();
  test_zbc();
  return nvmaxtest::report("NvMaxwellLtcTest");
}
