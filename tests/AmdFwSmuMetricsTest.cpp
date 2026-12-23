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

// Host test of AmdFwSmuMetrics (docs/Hardware/AMD/FirmwarePspSmu.md 15.4 and 15.5, the table companions): the layout each back end's
// firmware fills (thresholds on both sides), the field of every temperature and fan reading at the companion's offsets (typed into this test
// from the companion tables, not taken from the generated header), the unit conversions (whole degrees, hundredths, Q10, percent PWM),
// 15.0.8's hottest active HBM stack, sensors a back end does not report, truncated copies and single-bit flips.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"

using namespace hardware::amd_fw;
using swsmu::Backend;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = %llu, expected %llu\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = MetricsSensor;

MetricsSource source(Backend backend, IpVersion mp1, uint32_t fw = 0, uint32_t if_version = 0, bool apu = false, uint64_t umc = 0) {
  MetricsSource s;
  s.backend = backend;
  s.mp1 = mp1;
  s.firmware_version = fw;
  s.driver_if_version = if_version;
  s.apu = apu;
  s.umc_active_mask = umc;
  return s;
}

void put16(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  b.at(at) = static_cast<uint8_t>(v);
  b.at(at + 1) = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  put16(b, at, v & 0xFFFF);
  put16(b, at + 2, v >> 16);
}

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

uint32_t reading(const AmdFwMetricsReader& r, const std::vector<uint8_t>& b, S sensor, SmuStatus expect = SmuStatus::Ok) {
  uint32_t v = 0xDEADBEEF;
  const SmuStatus st = r.read(view(b), sensor, &v);
  if (st != expect) {
    printf("FAILED: sensor %u status %s, expected %s\n", static_cast<unsigned>(sensor), smu_status_name(st), smu_status_name(expect));
    ++g_failed;
  }
  return v;
}

MetricsLayout layout_of(const MetricsSource& s) {
  MetricsLayout l = MetricsLayout::None;
  CHECK(select_metrics_layout(s, &l));
  return l;
}

void test_layout_selection() {
  // Navi 1x: strictly after the threshold.
  CHECK(layout_of(source(Backend::Navi10, ip(11, 0, 0), 0x002A3B00)) == MetricsLayout::Navi10Legacy);
  CHECK(layout_of(source(Backend::Navi10, ip(11, 0, 0), 0x002A3B01)) == MetricsLayout::Navi10);
  CHECK(layout_of(source(Backend::Navi10, ip(11, 0, 5), 0x00351F00)) == MetricsLayout::Navi10Legacy);
  CHECK(layout_of(source(Backend::Navi10, ip(11, 0, 5), 0x00351F01)) == MetricsLayout::Navi10);
  CHECK(layout_of(source(Backend::Navi10, ip(11, 0, 9), 0x00341C00)) == MetricsLayout::Navi12Legacy);
  CHECK(layout_of(source(Backend::Navi10, ip(11, 0, 9), 0x00341C01)) == MetricsLayout::Navi12);
  MetricsLayout l;
  CHECK(!select_metrics_layout(source(Backend::Navi10, ip(11, 0, 7), 0x00400000), &l));
  // Sienna Cichlid class: from the threshold on.
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A42FF)) == MetricsLayout::SiennaV1);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A4300)) == MetricsLayout::SiennaV2);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A48FF)) == MetricsLayout::SiennaV2);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A4900)) == MetricsLayout::SiennaV3);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 11), 0x412CFF)) == MetricsLayout::SiennaV1);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 11), 0x412D00)) == MetricsLayout::SiennaV2);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 12), 0x3B22FF)) == MetricsLayout::SiennaV1);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 12), 0x3B2300)) == MetricsLayout::SiennaV2);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 13), 0x4910FF)) == MetricsLayout::SiennaV1);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 13), 0x491100)) == MetricsLayout::SiennaV2);
  CHECK(layout_of(source(Backend::SiennaCichlid, ip(11, 0, 13), 0xFFFFFFFF)) == MetricsLayout::SiennaV2);   // V3 is 11.0.7 only
  CHECK(!select_metrics_layout(source(Backend::SiennaCichlid, ip(11, 0, 0), 0), &l));
  // Van Gogh by driver interface version.
  CHECK(layout_of(source(Backend::Vangogh, ip(11, 5, 0), 0, 2)) == MetricsLayout::VangoghLegacy);
  CHECK(layout_of(source(Backend::Vangogh, ip(11, 5, 0), 0, 3)) == MetricsLayout::Vangogh);
  // 13.0.6 class.
  CHECK(layout_of(source(Backend::Smu13_0_6, ip(13, 0, 6), 0x4556900, 0, true)) == MetricsLayout::Smu13_0_6V1);
  CHECK(layout_of(source(Backend::Smu13_0_6, ip(13, 0, 6), 0x4556901, 0, true)) == MetricsLayout::Smu13_0_6V0);
  CHECK(layout_of(source(Backend::Smu13_0_6, ip(13, 0, 6), 0x100, 0, false)) == MetricsLayout::Smu13_0_6V0);
  CHECK(layout_of(source(Backend::Smu13_0_6, ip(13, 0, 14), 0x100, 0, false)) == MetricsLayout::Smu13_0_6V0);
  CHECK(layout_of(source(Backend::Smu13_0_12, ip(13, 0, 12), 0x00561DFF)) == MetricsLayout::Smu13_0_6V2);
  CHECK(layout_of(source(Backend::Smu13_0_12, ip(13, 0, 12), 0x00561E00)) == MetricsLayout::Smu13_0_12Static);
  // One layout elsewhere; none on 15.0.0.
  CHECK(layout_of(source(Backend::Smu13_0_0, ip(13, 0, 0))) == MetricsLayout::Single);
  CHECK(layout_of(source(Backend::Smu15_0_0, ip(15, 0, 0))) == MetricsLayout::None);
  CHECK(!select_metrics_layout(source(Backend::Count, ip(13, 0, 0)), &l));
  CHECK(metrics_layout_name(MetricsLayout::SiennaV3)[0] == 's');
}

void test_conversions() {
  CHECK_EQ(q10_to_millidegrees(0), 0);
  CHECK_EQ(q10_to_millidegrees(45u << 10), 45000);
  CHECK_EQ(q10_to_millidegrees((45u << 10) | 0x200), 45500);    // .5
  CHECK_EQ(q10_to_millidegrees((45u << 10) | 0x3FF), 45999);    // 1023/1024 = .999
  CHECK_EQ(q10_to_millidegrees(0xFFFFFFFFu), 4194303u * 1000u + 999u);
  CHECK_EQ(percent_to_pwm(0), 0);
  CHECK_EQ(percent_to_pwm(50), 127);
  CHECK_EQ(percent_to_pwm(99), 252);
  CHECK_EQ(percent_to_pwm(100), 255);
  CHECK_EQ(percent_to_pwm(200), 255);
  CHECK_EQ(percent_to_pwm(0xFFFFFFFFu), 255);
}

// Every reported sensor's field, set to a distinct value, reads back through the reader at the companion's offset; the others say
// NotSupported. `offsets` are in MetricsSensor order, 0xFFFFFFFF = not reported.
struct Expect {
  uint32_t offset;
  uint32_t raw;
  uint32_t value;
};
constexpr uint32_t kNo = 0xFFFFFFFFu;

void check_layout(const char* name, const MetricsSource& s, MetricsLayout layout, uint32_t bytes, const Expect (&e)[kMetricsSensorCount],
                  bool wide = false) {
  AmdFwMetricsReader r;
  if (!r.init(s)) {
    printf("FAILED: init %s\n", name);
    ++g_failed;
    return;
  }
  if (r.layout() != layout || r.bytes() != bytes) {
    printf("FAILED: %s layout %s bytes %u, expected %s %u\n", name, metrics_layout_name(r.layout()), r.bytes(), metrics_layout_name(layout), bytes);
    ++g_failed;
  }
  std::vector<uint8_t> b(bytes, 0);
  for (const Expect& x : e) {
    if (x.offset == kNo) continue;
    if (wide) put32(b, x.offset, x.raw); else put16(b, x.offset, x.raw);
  }
  for (uint32_t i = 0; i < kMetricsSensorCount; ++i) {
    const S sensor = static_cast<S>(i);
    if (e[i].offset == kNo) {
      CHECK(!r.reports(sensor));
      reading(r, b, sensor, SmuStatus::NotSupported);
      continue;
    }
    CHECK(r.reports(sensor));
    const uint32_t v = reading(r, b, sensor);
    if (v != e[i].value) {
      printf("FAILED: %s sensor %u = %u, expected %u\n", name, i, v, e[i].value);
      ++g_failed;
    }
  }
  // Truncation: every shorter copy is refused, never read past.
  for (uint32_t n = 0; n < bytes; n += (n < 16 ? 1 : 7)) {
    uint32_t v = 0;
    CHECK(r.read(ConstByteView(b.data(), n), S::HotspotTemperature, &v) == SmuStatus::InvalidArgument);
  }
}

void test_dgpus() {
  // Navi 1x: TemperatureEdge 0x22, Hotspot 0x24, Mem 0x26, VrGfx 0x28, VrSoc 0x2E, CurrFanSpeed 0x3E in every variant; the table is the
  // 120-byte union.
  const Expect navi[] = {{0x22, 40, 40000}, {0x24, 55, 55000}, {0x26, 60, 60000}, {0x28, 61, 61000}, {0x2E, 62, 62000}, {kNo, 0, 0},
                         {0x3E, 1800, 1800}, {kNo, 0, 0}};
  check_layout("navi10-legacy", source(Backend::Navi10, ip(11, 0, 0), 0x002A3B00), MetricsLayout::Navi10Legacy, 120, navi);
  check_layout("navi10", source(Backend::Navi10, ip(11, 0, 0), 0x002A3B01), MetricsLayout::Navi10, 120, navi);
  check_layout("navi12-legacy", source(Backend::Navi10, ip(11, 0, 9), 0x00341C00), MetricsLayout::Navi12Legacy, 120, navi);
  check_layout("navi12", source(Backend::Navi10, ip(11, 0, 9), 0x00341C01), MetricsLayout::Navi12, 120, navi);
  // Sienna Cichlid V1: Edge 0x4A, Hotspot 0x4C, Mem 0x4E, VrGfx 0x50, VrSoc 0x56, fan 0x66; V2 and V3 move the fan to 0x7A. The table is
  // SmuMetricsExternal_t (200 bytes).
  const Expect sienna1[] = {{0x4A, 41, 41000}, {0x4C, 70, 70000}, {0x4E, 66, 66000}, {0x50, 50, 50000}, {0x56, 51, 51000}, {kNo, 0, 0},
                            {0x66, 2100, 2100}, {kNo, 0, 0}};
  const Expect sienna2[] = {{0x4A, 41, 41000}, {0x4C, 70, 70000}, {0x4E, 66, 66000}, {0x50, 50, 50000}, {0x56, 51, 51000}, {kNo, 0, 0},
                            {0x7A, 2100, 2100}, {kNo, 0, 0}};
  check_layout("sienna-v1", source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A4200), MetricsLayout::SiennaV1, 200, sienna1);
  check_layout("sienna-v2", source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A4300), MetricsLayout::SiennaV2, 200, sienna2);
  check_layout("sienna-v3", source(Backend::SiennaCichlid, ip(11, 0, 7), 0x3A4900), MetricsLayout::SiennaV3, 200, sienna2);
  check_layout("navy-flounder-v2", source(Backend::SiennaCichlid, ip(11, 0, 11), 0x412D00), MetricsLayout::SiennaV2, 200, sienna2);
  // Arcturus: Edge 0x1C, Hotspot 0x1E, HBM 0x20, VrGfx 0x22, VrSoc 0x24, VrMem 0x26, fan 0x2C (96 bytes).
  const Expect arcturus[] = {{0x1C, 30, 30000}, {0x1E, 31, 31000}, {0x20, 32, 32000}, {0x22, 33, 33000}, {0x24, 34, 34000},
                             {0x26, 35, 35000}, {0x2C, 900, 900}, {kNo, 0, 0}};
  check_layout("arcturus", source(Backend::Arcturus, ip(11, 0, 2)), MetricsLayout::Single, 96, arcturus);
  // Aldebaran: Edge 0x20, Hotspot 0x22, HBM 0x24, VrGfx 0x26, VrSoc 0x28, VrMem 0x2A, no fan (120 bytes).
  const Expect aldebaran[] = {{0x20, 30, 30000}, {0x22, 31, 31000}, {0x24, 32, 32000}, {0x26, 33, 33000}, {0x28, 34, 34000},
                              {0x2A, 35, 35000}, {kNo, 0, 0}, {kNo, 0, 0}};
  check_layout("aldebaran", source(Backend::Aldebaran, ip(13, 0, 2)), MetricsLayout::Single, 120, aldebaran);
}

void test_smu13_smu14_dgpus() {
  // 13.0.0 / 13.0.7: AvgTemperature[13] at 0x78 (EDGE 0, HOTSPOT 1, MEM 4, VR_GFX 5, VR_SOC 8), AvgFanPwm (u8, percent) at 0x96, AvgFanRpm
  // at 0x98; the table is SmuMetricsExternal_t (392 bytes).
  for (Backend backend : {Backend::Smu13_0_0, Backend::Smu13_0_7}) {
    AmdFwMetricsReader r;
    CHECK(r.init(source(backend, backend == Backend::Smu13_0_0 ? ip(13, 0, 0) : ip(13, 0, 7))));
    CHECK_EQ(r.bytes(), 392);
    std::vector<uint8_t> b(392, 0);
    for (uint32_t i = 0; i < 13; ++i) put16(b, 0x78 + 2 * i, 20 + i);
    b.at(0x96) = 40;
    put16(b, 0x98, 1234);
    CHECK_EQ(reading(r, b, S::EdgeTemperature), 20000);
    CHECK_EQ(reading(r, b, S::HotspotTemperature), 21000);
    CHECK_EQ(reading(r, b, S::MemoryTemperature), 24000);
    CHECK_EQ(reading(r, b, S::VrGfxTemperature), 25000);
    CHECK_EQ(reading(r, b, S::VrSocTemperature), 28000);
    reading(r, b, S::VrMemTemperature, SmuStatus::NotSupported);
    CHECK_EQ(reading(r, b, S::FanRpm), 1234);
    CHECK_EQ(reading(r, b, S::FanPwm), 40 * 255 / 100);
    b.at(0x96) = 100;
    CHECK_EQ(reading(r, b, S::FanPwm), 255);
    b.at(0x96) = 250;   // above 100 %: saturated
    CHECK_EQ(reading(r, b, S::FanPwm), 255);
  }
  // 14.0.2: AvgTemperature[12] at 0x8C (VR_SOC is 6), AvgFanPwm 0xA8, AvgFanRpm 0xAA; SmuMetricsExternal_t is 412 bytes.
  AmdFwMetricsReader r;
  CHECK(r.init(source(Backend::Smu14_0_2, ip(14, 0, 2))));
  CHECK_EQ(r.bytes(), 412);
  std::vector<uint8_t> b(412, 0);
  for (uint32_t i = 0; i < 12; ++i) put16(b, 0x8C + 2 * i, 30 + i);
  b.at(0xA8) = 10;
  put16(b, 0xAA, 777);
  CHECK_EQ(reading(r, b, S::EdgeTemperature), 30000);
  CHECK_EQ(reading(r, b, S::HotspotTemperature), 31000);
  CHECK_EQ(reading(r, b, S::MemoryTemperature), 34000);
  CHECK_EQ(reading(r, b, S::VrGfxTemperature), 35000);
  CHECK_EQ(reading(r, b, S::VrSocTemperature), 36000);
  CHECK_EQ(reading(r, b, S::FanRpm), 777);
  CHECK_EQ(reading(r, b, S::FanPwm), 25);
}

void test_apus() {
  // GfxTemperature = edge, SocTemperature = hotspot, hundredths of a degree.
  struct Apu {
    const char* name;
    MetricsSource s;
    MetricsLayout layout;
    uint32_t bytes, gfx, soc;
  };
  const Apu apus[] = {
      {"renoir", source(Backend::Renoir, ip(12, 0, 0)), MetricsLayout::Single, 148, 0x78, 0x7A},
      {"yellow-carp", source(Backend::YellowCarp, ip(13, 0, 1)), MetricsLayout::Single, 116, 0x50, 0x52},
      {"13.0.4", source(Backend::Smu13_0_4, ip(13, 0, 4)), MetricsLayout::Single, 160, 0x50, 0x52},
      {"13.0.5", source(Backend::Smu13_0_5, ip(13, 0, 5)), MetricsLayout::Single, 36, 0x1C, 0x1E},
      {"14.0.0", source(Backend::Smu14_0_0, ip(14, 0, 0)), MetricsLayout::Single, 272, 0x60, 0x62},
      {"cyan-skillfish", source(Backend::CyanSkillfish, ip(11, 0, 8)), MetricsLayout::Single, 244, 0x46, 0x6C},
      {"vangogh", source(Backend::Vangogh, ip(11, 5, 0), 0, 3), MetricsLayout::Vangogh, 168, 0x48, 0x4A},
      {"vangogh-legacy", source(Backend::Vangogh, ip(11, 5, 0), 0, 2), MetricsLayout::VangoghLegacy, 100, 0x5C, 0x5E},
  };
  for (const Apu& a : apus) {
    const Expect e[] = {{a.gfx, 4567, 45670}, {a.soc, 6001, 60010}, {kNo, 0, 0}, {kNo, 0, 0}, {kNo, 0, 0}, {kNo, 0, 0}, {kNo, 0, 0},
                        {kNo, 0, 0}};
    check_layout(a.name, a.s, a.layout, a.bytes, e);
  }
}

void test_q10() {
  const uint32_t t1 = (91u << 10) | 0x100;   // 91.25
  const uint32_t t2 = (72u << 10) | 0x200;   // 72.5
  const uint32_t t3 = 66u << 10;
  // 13.0.6 V0 / V1: MaxSocketTemperature 0x4, MaxVrTemperature 0x8, MaxHbmTemperature 0xC. V2 and 13.0.12: 0x8, 0xC, 0x10.
  const Expect v0[] = {{kNo, 0, 0}, {0x4, t1, 91250}, {0xC, t3, 66000}, {kNo, 0, 0}, {0x8, t2, 72500}, {kNo, 0, 0}, {kNo, 0, 0}, {kNo, 0, 0}};
  const Expect v2[] = {{kNo, 0, 0}, {0x8, t1, 91250}, {0x10, t3, 66000}, {kNo, 0, 0}, {0xC, t2, 72500}, {kNo, 0, 0}, {kNo, 0, 0}, {kNo, 0, 0}};
  check_layout("13.0.6-v0", source(Backend::Smu13_0_6, ip(13, 0, 6), 0x5550000), MetricsLayout::Smu13_0_6V0, 2268, v0, true);
  check_layout("13.0.6-v1", source(Backend::Smu13_0_6, ip(13, 0, 6), 0x4550000, 0, true), MetricsLayout::Smu13_0_6V1, 1868, v0, true);
  check_layout("13.0.12-v2", source(Backend::Smu13_0_12, ip(13, 0, 12), 0x00560000), MetricsLayout::Smu13_0_6V2, 1200, v2, true);
  check_layout("13.0.12-static", source(Backend::Smu13_0_12, ip(13, 0, 12), 0x00561E00), MetricsLayout::Smu13_0_12Static, 1284, v2, true);
}

void test_15_0_8() {
  // MaxSocketTemperature 0x8, MaxVrTemperature 0xC, HbmTemperature[12] at 0x10 (u32 Q10); the table is MetricsTable_t (1128 bytes).
  std::vector<uint8_t> b(1128, 0);
  put32(b, 0x8, 80u << 10);
  put32(b, 0xC, 60u << 10);
  for (uint32_t i = 0; i < 12; ++i) put32(b, 0x10 + 4 * i, (40u + 5 * i) << 10);
  AmdFwMetricsReader r;
  // Stacks 0 and 2 fully active, stack 1 partly (0x7): stack 2 (50 degrees) is the hottest counted; stack 1 (45) is skipped either way.
  CHECK(r.init(source(Backend::Smu15_0_8, ip(15, 0, 8), 0, 0, false, 0xF7F)));
  CHECK(r.layout() == MetricsLayout::Single && r.bytes() == 1128);
  CHECK_EQ(reading(r, b, S::HotspotTemperature), 80000);
  CHECK_EQ(reading(r, b, S::VrSocTemperature), 60000);
  CHECK_EQ(reading(r, b, S::MemoryTemperature), 50000);
  reading(r, b, S::EdgeTemperature, SmuStatus::NotSupported);
  reading(r, b, S::FanRpm, SmuStatus::NotSupported);
  // Stack 11 only: the last element.
  CHECK(r.init(source(Backend::Smu15_0_8, ip(15, 0, 8), 0, 0, false, uint64_t{0xF} << 44)));
  CHECK_EQ(reading(r, b, S::MemoryTemperature), 95000);
  // Every stack: the maximum.
  CHECK(r.init(source(Backend::Smu15_0_8, ip(15, 0, 8), 0, 0, false, 0xFFFFFFFFFFFFull)));
  CHECK_EQ(reading(r, b, S::MemoryTemperature), 95000);
  // Bits beyond the 12 stacks of the layout are not read.
  CHECK(r.init(source(Backend::Smu15_0_8, ip(15, 0, 8), 0, 0, false, uint64_t{0xF} << 48)));
  reading(r, b, S::MemoryTemperature, SmuStatus::NotSupported);
  // No active stack: no reading.
  CHECK(r.init(source(Backend::Smu15_0_8, ip(15, 0, 8), 0, 0, false, 0)));
  reading(r, b, S::MemoryTemperature, SmuStatus::NotSupported);
  uint32_t v = 0;
  CHECK(r.read(ConstByteView(b.data(), 1127), S::MemoryTemperature, &v) == SmuStatus::InvalidArgument);
}

void test_refusals() {
  AmdFwMetricsReader r;
  std::vector<uint8_t> b(4096, 0);
  uint32_t v = 0;
  CHECK(r.read(view(b), S::EdgeTemperature, &v) == SmuStatus::InvalidArgument);   // not initialised
  CHECK(!r.reports(S::EdgeTemperature));
  CHECK(!r.init(source(Backend::Navi10, ip(11, 0, 7))));                           // not a Navi 1x MP1
  CHECK(r.read(view(b), S::EdgeTemperature, &v) == SmuStatus::InvalidArgument);   // a failed init leaves it unusable
  CHECK(!r.init(source(Backend::Count, ip(0, 0, 0))));
  // 15.0.0: no metrics table in the companions, so nothing is reported.
  CHECK(r.init(source(Backend::Smu15_0_0, ip(15, 0, 0))));
  CHECK(r.layout() == MetricsLayout::None && r.bytes() == 0);
  for (uint32_t i = 0; i < kMetricsSensorCount; ++i) CHECK(r.read(view(b), static_cast<S>(i), &v) == SmuStatus::NotSupported);
  CHECK(r.init(source(Backend::Smu13_0_0, ip(13, 0, 0))));
  CHECK(r.read(view(b), S::Count, &v) == SmuStatus::InvalidArgument);
  // Re-initialising for another back end drops the old fields.
  CHECK(r.init(source(Backend::YellowCarp, ip(13, 0, 1))));
  CHECK(!r.reports(S::FanRpm));
}

void test_bit_flips() {
  // A single-bit flip anywhere in the copy changes at most the reading whose field holds that bit.
  AmdFwMetricsReader r;
  CHECK(r.init(source(Backend::Smu13_0_0, ip(13, 0, 0))));
  std::vector<uint8_t> b(392, 0);
  for (uint32_t i = 0; i < 13; ++i) put16(b, 0x78 + 2 * i, 50);
  uint32_t before[kMetricsSensorCount] = {};
  for (uint32_t i = 0; i < kMetricsSensorCount; ++i) (void)r.read(view(b), static_cast<S>(i), &before[i]);
  const uint32_t field_offsets[] = {0x78, 0x7A, 0x80, 0x82, 0x88, kNo, 0x98, 0x96};
  const uint32_t field_bytes[] = {2, 2, 2, 2, 2, 0, 2, 1};
  for (uint32_t byte = 0; byte < b.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      b[byte] ^= static_cast<uint8_t>(1u << bit);
      for (uint32_t i = 0; i < kMetricsSensorCount; ++i) {
        uint32_t v = 0;
        const SmuStatus st = r.read(view(b), static_cast<S>(i), &v);
        const bool inside = field_offsets[i] != kNo && byte >= field_offsets[i] && byte < field_offsets[i] + field_bytes[i];
        if (field_offsets[i] == kNo) {
          CHECK(st == SmuStatus::NotSupported);
        } else if (!inside && v != before[i]) {
          printf("FAILED: flip of byte 0x%x bit %u changed sensor %u\n", byte, bit, i);
          ++g_failed;
        } else if (inside && v == before[i]) {
          printf("FAILED: flip of byte 0x%x bit %u did not change sensor %u\n", byte, bit, i);
          ++g_failed;
        }
      }
      b[byte] ^= static_cast<uint8_t>(1u << bit);
    }
  }
}

}  // namespace

int main() {
  test_layout_selection();
  test_conversions();
  test_dgpus();
  test_smu13_smu14_dgpus();
  test_apus();
  test_q10();
  test_15_0_8();
  test_refusals();
  test_bit_flips();
  if (g_failed) {
    printf("AmdFwSmuMetricsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuMetricsTest: all passed\n");
  return 0;
}
