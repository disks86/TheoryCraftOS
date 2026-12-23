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

// The Kepler L2 cache (docs/Hardware/Nvidia/NVE0Kepler.md 5.7, 7.4 step 4, 9.7, 11.8, 14.2): unit counts with disabled partitions,
// the tag RAM sizing worked by hand, the LTC init order, the CBC clear with its one 2 s budget, ZBC, flush/invalidate and the
// LTC interrupt walk.
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerLtc.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

void counts() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x022438, 4);
    bar0.poke(0x022554, 0xfffffff4);   // partition 2 disabled; bits at and above the count do not matter
    bar0.poke(0x17e8dc, 0x20000000);
    NvKeplerLtcCounts c;
    CHECK(nvk_ltc_counts(bar0, &c) == NvKeplerStatus::Ok);
    CHECK(c.partitions == 4 && c.ltcs == 3 && c.slices == 2);
    CHECK(bar0.writes().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    NvKeplerLtcCounts c;
    CHECK(nvk_ltc_counts(bar0, &c) == NvKeplerStatus::BadState);   // no partitions
    bar0.poke(0x022438, 2);
    bar0.poke(0x022554, 3);
    bar0.poke(0x17e8dc, 0x20000000);
    CHECK(nvk_ltc_counts(bar0, &c) == NvKeplerStatus::BadState);   // all disabled
    bar0.poke(0x022554, 0);
    bar0.poke(0x17e8dc, 0);
    CHECK(nvk_ltc_counts(bar0, &c) == NvKeplerStatus::BadState);   // no slices
    bar0.poke(0x022438, 9);
    bar0.poke(0x17e8dc, 0x20000000);
    CHECK(nvk_ltc_counts(bar0, &c) == NvKeplerStatus::BadState);   // more than this unit's limit
    bar0.set_dead(true);
    CHECK(nvk_ltc_counts(bar0, &c) == NvKeplerStatus::DeviceLost);
    CHECK(nvk_ltc_counts(bar0, nullptr) == NvKeplerStatus::BadArgument);
  }
}

void tag_ram() {
  // 2 GiB, 4 LTCs: (2^31 >> 17) / 4 = 4096 tags; align 0x2000; margin 0x6000; 64 lines of 0x6000 + margin + align.
  {
    const Optional<NvKeplerTagRam> t = nvk_ltc_tag_ram(2ull << 30, 4, false);
    CHECK(t.has_value() && t.value().tags == 4096 && t.value().align == 0x2000 && t.value().margin == 0x6000);
    CHECK(t.value().bytes == 64ull * 0x6000 + 0x6000 + 0x2000);
    // Base for a block at 0x7ff00000: roundup(0x7ff06000, 0x2000) / 0x2000.
    CHECK(nvk_ltc_tag_base(0x7ff00000, t.value()).value() == 0x7ff06000 / 0x2000);
    CHECK(!nvk_ltc_tag_base(0x7ff00001, t.value()).has_value());
  }
  {
    // 3 LTCs: align 0x1800 (not a power of two), base rounds up.
    const Optional<NvKeplerTagRam> t = nvk_ltc_tag_ram(1536ull << 20, 3, false);
    CHECK(t.value().tags == 3072 && t.value().align == 0x1800);
    CHECK(nvk_ltc_tag_base(0x5ff00000, t.value()).value() == (0x5ff06000 + 0x1800 - 1) / 0x1800);
  }
  {
    // Tags capped at 2^17, or 2^16 with 16 tag bits; rounded up to 64.
    CHECK(nvk_ltc_tag_ram(1ull << 40, 8, false).value().tags == (1u << 17));
    CHECK(nvk_ltc_tag_ram(1ull << 40, 8, true).value().tags == (1u << 16));
    CHECK(nvk_ltc_tag_ram(100ull << 17, 1, false).value().tags == 64);   // 25 tags round up to 64
    // 8 LTCs: align 0x4000, margin still 0x6000; 16 LTCs would raise the margin but is refused.
    CHECK(nvk_ltc_tag_ram(1ull << 30, 8, false).value().margin == 0x6000);
    CHECK(!nvk_ltc_tag_ram(1ull << 30, 0, false).has_value());
    CHECK(!nvk_ltc_tag_ram(1ull << 30, 9, false).has_value());
  }
  {
    NvKeplerTagRam none;
    CHECK(!nvk_ltc_tag_base(0x1000, none).has_value());
  }
}

void init() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  bar0.poke(0x17e8c0, 0x00000005);
  NvKeplerLtcCounts c;
  c.ltcs = 3;
  c.slices = 2;
  nvk_ltc_init(bar0, c, 0x3ffc4, true);
  CHECK(bar0.wrote_exactly({{0x17e8d8, 3}, {0x17e000, 3}, {0x17e8d4, 0x3ffc4}, {0x17e8c0, 0x00000007}}));
  const uint64_t at = bar0.write_count();
  nvk_ltc_init(bar0, c, 0x10, false);
  CHECK(bar0.wrote_exactly({{0x17e8d8, 3}, {0x17e000, 3}, {0x17e8d4, 0x10}, {0x17e8c0, 0x00000005}}, at));
}

void cbc_clear() {
  NvKeplerLtcCounts c;
  c.ltcs = 2;
  c.slices = 2;
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    for (uint32_t l = 0; l < 2; ++l)
      for (uint32_t s = 0; s < 2; ++s) bar0.define(0x1410c8 + l * 0x2000 + s * 0x400).script({0x4, 0x4, 0});
    CHECK(nvk_ltc_cbc_clear(bar0, time, c, 0, 4095) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x17e8cc, 0}, {0x17e8d0, 4095}, {0x17e8c8, 4}}));
    CHECK(bar0.read_count(0x1410c8) >= 1 && bar0.read_count(0x1430c8 + 0x400) >= 1);
  }
  {
    // One slice of the second LTC stays busy: Timeout after 2 s in all, not 2 s per slice.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.define(0x1410c8 + 0x2000 + 0x400).read_only().reset_value(0x4);
    CHECK(nvk_ltc_cbc_clear(bar0, time, c, 0, 1) == NvKeplerStatus::Timeout);
    CHECK(time.now_us() - 1'000'000 >= 2'000'000 && time.now_us() - 1'000'000 < 2'100'000);   // (the fake clock starts at 1 s)
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    CHECK(nvk_ltc_cbc_clear(bar0, time, c, 5, 4) == NvKeplerStatus::BadArgument);
    NvKeplerLtcCounts none;
    CHECK(nvk_ltc_cbc_clear(bar0, time, none, 0, 4) == NvKeplerStatus::BadArgument);
    CHECK(bar0.writes().empty());
    bar0.set_dead(true);
    CHECK(nvk_ltc_cbc_clear(bar0, time, c, 0, 4) == NvKeplerStatus::DeviceLost);
  }
}

void zbc() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  const uint32_t words[4] = {0x3f800000, 0, 0, 0x3f800000};
  CHECK(nvk_ltc_zbc_color(bar0, 3, ArrayView<const uint32_t>(words, 4)) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x17ea44, 3}, {0x17ea48, 0x3f800000}, {0x17ea4c, 0}, {0x17ea50, 0}, {0x17ea54, 0x3f800000}}));
  const uint64_t at = bar0.write_count();
  CHECK(nvk_ltc_zbc_depth(bar0, 15, 0x3f800000) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x17ea44, 15}, {0x17ea58, 0x3f800000}}, at));
  CHECK(nvk_ltc_zbc_color(bar0, 0, ArrayView<const uint32_t>(words, 4)) == NvKeplerStatus::BadArgument);
  CHECK(nvk_ltc_zbc_color(bar0, 16, ArrayView<const uint32_t>(words, 4)) == NvKeplerStatus::BadArgument);
  CHECK(nvk_ltc_zbc_color(bar0, 1, ArrayView<const uint32_t>(words, 3)) == NvKeplerStatus::BadArgument);
  CHECK(nvk_ltc_zbc_depth(bar0, 0, 0) == NvKeplerStatus::BadArgument);
  CHECK(bar0.write_count() == at + 2);
}

void flush() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.define(0x070010).self_clearing(0x3, 2);
    bar0.define(0x070004).self_clearing(0x3, 0);
    CHECK(nvk_l2_flush(bar0, time) == NvKeplerStatus::Ok);
    CHECK(nvk_l2_invalidate(bar0, time) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x070010, 1}, {0x070004, 1}}));
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    CHECK(nvk_l2_flush(bar0, time) == NvKeplerStatus::Timeout);   // plain storage: the 1 stays
    CHECK(time.now_us() - 1'000'000 >= 2'000'000);
    bar0.set_dead(true);
    CHECK(nvk_l2_invalidate(bar0, time) == NvKeplerStatus::DeviceLost);
  }
}

void interrupt() {
  NvKeplerLtcCounts c;
  c.ltcs = 3;
  c.slices = 2;
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x00017c, 0x00000005 | 0x80);   // LTC 0 and 2; bit 7 is beyond the count
    const uint32_t a = 0x141020 + 0x400, b = 0x141020 + 2 * 0x2000;
    bar0.define(a).write_one_to_clear(0xffff).reset_value(kLtsEvictedCb | kLtsEccSecError);
    bar0.define(b).write_one_to_clear(0xffff).reset_value(kLtsIllegalCompstat);
    NvKeplerLtcIntr r;
    CHECK(nvk_ltc_intr(bar0, c, &r) == NvKeplerStatus::Ok);
    CHECK(r.pending == 0x85 && r.count == 2 && !r.truncated);
    CHECK(r.events[0].ltc == 0 && r.events[0].slice == 1 && r.events[0].status == (kLtsEvictedCb | kLtsEccSecError));
    CHECK(r.events[1].ltc == 2 && r.events[1].slice == 0 && r.events[1].status == kLtsIllegalCompstat);
    CHECK(bar0.wrote_exactly({{a, kLtsEvictedCb | kLtsEccSecError}, {b, kLtsIllegalCompstat}}));
    CHECK(bar0.peek(a) == 0 && bar0.peek(b) == 0);
    CHECK(bar0.read_count(0x141020 + 0x2000) == 0);   // LTC 1 not pending: not read
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.set_dead(true);
    NvKeplerLtcIntr r;
    CHECK(nvk_ltc_intr(bar0, c, &r) == NvKeplerStatus::DeviceLost);
    CHECK(bar0.writes().empty());
    CHECK(nvk_ltc_intr(bar0, c, nullptr) == NvKeplerStatus::BadArgument);
  }
  CHECK(__builtin_strcmp(nvk_lts_intr_name(kLtsBlkactivityErr), "BLKACTIVITY_ERR") == 0);
  CHECK(nvk_lts_intr_name(0x80) == nullptr && nvk_lts_intr_name(0x3) == nullptr);
}

}  // namespace

int main() {
  counts();
  tag_ram();
  init();
  cbc_clear();
  zbc();
  flush();
  interrupt();
  return nvktest::report("NvKeplerLtcTest");
}
