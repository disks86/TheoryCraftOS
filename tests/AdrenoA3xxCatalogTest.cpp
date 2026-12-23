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

// Host test of the A3xx catalog and generated tables against docs/Hardware/Qualcomm/AdrenoA3xx.md 1, 4, 7, 8.1, 15.3 and the companions: the chip
// table, chip IDs from every compatible form (with truncated and bit-flipped strings), the legacy qcom,chipid property, the revision classes, the
// VBIF sequences per chip in the document's order, the per-chip RBBM values, the clocks per binding, the operating-point parser (truncation and every
// bit flip of a table), the bandwidth vote, the protect table against the encoding rule, and spot checks of the generated tables.
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormatTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "FakePlatformBus.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t id_of(const char* compatible) {
  const Optional<uint32_t> id = chip_id_from_compatible(compatible);
  return id.has_value() ? id.value() : 0xDEADu;
}

void test_chip_table() {
  CHECK(chip_table().size() == kChipCount);
  struct Row {
    uint32_t id;
    Chip chip;
    uint32_t gpu_id, gmem;
    uint8_t sps;
    bool ocmem;
    const char* pm4;
  };
  const Row rows[] = {
      {0x03000520, Chip::A305, 305, 256 * 1024, 1, false, "a300_pm4.fw"},  {0x03000512, Chip::A305B, 0, 128 * 1024, 1, true, "a330_pm4.fw"},
      {0x03000600, Chip::A306, 307, 128 * 1024, 1, false, "a300_pm4.fw"},  {0x03000620, Chip::A306A, 308, 128 * 1024, 1, false, "a300_pm4.fw"},
      {0x03020000, Chip::A320, 320, 512 * 1024, 4, false, "a300_pm4.fw"},  {0x03020001, Chip::A320, 320, 512 * 1024, 4, false, "a300_pm4.fw"},
      {0x03020002, Chip::A320, 320, 512 * 1024, 4, false, "a300_pm4.fw"},  {0x03030000, Chip::A330, 330, 1024 * 1024, 4, true, "a330_pm4.fw"},
      {0x03030001, Chip::A330, 330, 1024 * 1024, 4, true, "a330_pm4.fw"},  {0x03030002, Chip::A330, 330, 1024 * 1024, 4, true, "a330_pm4.fw"},
  };
  for (const Row& row : rows) {
    const ChipInfo* info = find_chip(row.id);
    CHECK(info != nullptr);
    if (!info) continue;
    CHECK(info->chip == row.chip && info->gpu_id == row.gpu_id && info->gmem_bytes == row.gmem && info->shader_cores == row.sps &&
          info->gmem_in_ocmem == row.ocmem && std::string(info->pm4_firmware) == row.pm4);
    CHECK(std::string(info->pfp_firmware) == (row.ocmem ? "a330_pfp.fw" : "a300_pfp.fw"));
  }
  // IDs of no row: other patches, other generations.
  for (const uint32_t id : {0x03000521u, 0x03020003u, 0x03030003u, 0x02000000u, 0x04000500u, 0u, 0xFFFFFFFFu}) CHECK(find_chip(id) == nullptr);
  CHECK(!chip_config(0x04000500).valid());
  CHECK(&chip_info(Chip::A330) == find_chip(0x03030000));
}

void test_compatible() {
  CHECK(id_of("qcom,adreno-320.2") == 0x03020002);
  CHECK(id_of("qcom,adreno-330.0") == 0x03030000);
  CHECK(id_of("qcom,adreno-305.18") == 0x03000512);   // A305B
  CHECK(id_of("qcom,adreno-306.32") == 0x03000620);
  CHECK(id_of("amd,imageon-305.32") == 0x03000520);
  CHECK(id_of("qcom,adreno-03030002") == 0x03030002);
  CHECK(id_of("qcom,adreno-0303000A") == 0x0303000A);
  CHECK(id_of("qcom,adreno-0303000a") == 0x0303000A);
  // Not chip IDs.
  for (const char* bad : {"qcom,adreno", "qcom,adreno-3xx", "amd,imageon", "qcom,kgsl-3d0", "qcom,adreno-", "qcom,adreno-32", "qcom,adreno-320",
                          "qcom,adreno-320.", "qcom,adreno-3a0.1", "qcom,adreno-320.256", "qcom,adreno-320.x", "qcom,adreno-0303000", "qcom,adreno-030300000",
                          "qcom,adreno-0303000g", "amd,imageon-03030002", "qcom,adren-320.2", ""}) {
    CHECK(!chip_id_from_compatible(bad).has_value());
  }
  for (const char* generic : {"qcom,adreno", "qcom,adreno-3xx", "amd,imageon", "qcom,kgsl-3d0"}) CHECK(is_generic_compatible(generic));
  CHECK(!is_generic_compatible("qcom,adreno-320.2"));
  // Every truncation of a valid string either parses to the same chip or not at all (never to another chip).
  const std::string full = "qcom,adreno-320.2";
  for (size_t n = 0; n < full.size(); ++n) {
    const Optional<uint32_t> id = chip_id_from_compatible(StringView(full.data(), n));
    CHECK(!id.has_value());
  }
  // Bit flips: never a crash; a result is a well-formed ID.
  for (size_t i = 0; i < full.size(); ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      std::string flipped = full;
      flipped[i] = static_cast<char>(flipped[i] ^ (1 << bit));
      (void)chip_id_from_compatible(StringView(flipped.data(), flipped.size()));
    }
  }

  // chip_id_of: compatibles first, then the property; a node with neither has none.
  driver::PlatformDevice node = drivertest::FakePlatformBus::make("gpu@4300000", "qcom,adreno-320.2");
  (void)node.compatible[1].assign("qcom,adreno");
  node.compatible_count = 2;
  CHECK(chip_id_of(node, ConstByteView()).value() == 0x03020002);
  driver::PlatformDevice legacy = drivertest::FakePlatformBus::make("qcom,kgsl-3d0@4300000", "qcom,kgsl-3d0");
  const uint8_t cell[] = {0x03, 0x02, 0x00, 0x02};
  CHECK(chip_id_of(legacy, ConstByteView(cell, 4)).value() == 0x03020002);
  CHECK(!chip_id_of(legacy, ConstByteView(cell, 3)).has_value());
  CHECK(!chip_id_of(legacy, ConstByteView()).has_value());
}

void test_classes() {
  CHECK(patch_level_0(0x03000600) && patch_level_0(0x03020000) && patch_level_0(0x03030000));
  CHECK(!patch_level_0(0x03000620) && !patch_level_0(0x03020002) && !patch_level_0(0x03000520) && !patch_level_0(0x03000512));
  CHECK(chip_config(0x03030001).a330v2() && chip_config(0x03030002).a330v2() && !chip_config(0x03030000).a330v2());
  CHECK(chip_config(0x03020001).a320() && !chip_config(0x03030001).a320());
  CHECK(chip_config(0x03000600).a306_family() && chip_config(0x03000620).a306_family() && !chip_config(0x03000520).a306_family());
}

using V = std::vector<std::pair<uint32_t, uint32_t>>;
V vbif(uint32_t id) {
  V out;
  for (const RegisterValue& r : vbif_sequence(chip_config(id))) out.push_back({r.reg, r.value});
  return out;
}

void test_vbif() {
  CHECK(vbif(0x03000520) == V({{0x302c, 0x10101010}, {0x302d, 0x10101010}, {0x3034, 0x10101010}, {0x3035, 0x10101010}, {0x3036, 0x303},
                               {0x3030, 0x10101010}, {0x3031, 0x10101010}, {0x302a, 0xff}, {0x303c, 0x30}, {0x305e, 0x3c}, {0x305f, 0x003c003c}}));
  CHECK(vbif(0x03020002) == V({{0x302c, 0x10101010}, {0x302d, 0x10101010}, {0x3034, 0x10101010}, {0x3035, 0x10101010}, {0x3036, 0x303},
                               {0x3030, 0x10101010}, {0x3031, 0x10101010}, {0x302a, 0xff}, {0x303c, 0x30}, {0x305e, 0x3c}, {0x305f, 0x003c003c},
                               {0x301c, 0xff}, {0x301d, 0xa4}}));
  CHECK(vbif(0x03030000) == V({{0x302c, 0x18181818}, {0x302d, 0x18181818}, {0x3034, 0x18181818}, {0x3035, 0x18181818}, {0x3036, 0x303},
                               {0x3030, 0x18181818}, {0x3031, 0x18181818}, {0x302a, 0x3f}, {0x303c, 0x30}, {0x3049, 0x1}, {0x305e, 0x3f},
                               {0x305f, 0x003f003f}, {0x301c, 0x0001003f}, {0x301d, 0xa4}, {0x3001, 0x1}}));
  CHECK(vbif(0x03030002) == V({{0x301c, 0x0001003f}, {0x301d, 0xa4}, {0x302a, 0x3f}, {0x3036, 0x303}, {0x3049, 0x3}}));
  CHECK(vbif(0x03000512) == V({{0x302c, 0x00181818}, {0x3030, 0x00181818}, {0x3034, 0x18}, {0x3035, 0x18}, {0x3036, 0x303}, {0x3049, 0x3}}));
  CHECK(vbif(0x03000600) == V({{0x3049, 0x3}, {0x3034, 0xa}, {0x3035, 0xa}}));
  CHECK(vbif(0x03000620) == V({{0x3049, 0x3}, {0x3034, 0x10}, {0x3035, 0x10}}));
  CHECK(vbif(0x12345678).empty());
}

void test_rbbm_values() {
  CHECK(!rbbm_clock_ctl(chip_config(0x03000520)).has_value());
  CHECK(rbbm_clock_ctl(chip_config(0x03000512)).value() == 0xaaaaaaaa);
  CHECK(rbbm_clock_ctl(chip_config(0x03000600)).value() == 0xaaaaaaaa);
  CHECK(rbbm_clock_ctl(chip_config(0x03000620)).value() == 0xaaaaaaaa);
  CHECK(rbbm_clock_ctl(chip_config(0x03020000)).value() == 0xbfffffff);
  CHECK(rbbm_clock_ctl(chip_config(0x03030000)).value() == 0xbffcffff);
  CHECK(rbbm_clock_ctl(chip_config(0x03030001)).value() == 0xaaaaaaaa);
  CHECK(rbbm_gpr0_ctl(chip_config(0x03030002)).value() == 0x05515455);
  CHECK(rbbm_gpr0_ctl(chip_config(0x03030000)).value() == 0);
  CHECK(!rbbm_gpr0_ctl(chip_config(0x03020002)).has_value());
  CHECK(queue_thresholds(chip_config(0x03030000)) == 0x003e2008 && queue_thresholds(chip_config(0x03000512)) == 0x003e2008);
  CHECK(queue_thresholds(chip_config(0x03020002)) == 0x000e0602 && queue_thresholds(chip_config(0x03000600)) == 0x000e0602);
  CHECK(queue_thresholds(chip_config(0x03020002)) == adreno_cs::kQueueThresholdsA3xx);
  CHECK(queue_thresholds(chip_config(0x03030002)) == adreno_cs::kQueueThresholdsA330);
  CHECK(vbif_halt_mask(chip_config(0x03000600)) == 0x7 && vbif_halt_mask(chip_config(0x03000620)) == 0x7);
  CHECK(vbif_halt_mask(chip_config(0x03020002)) == 0x3f && vbif_halt_mask(chip_config(0x03030000)) == 0x3f);
}

void test_clocks() {
  const ChipConfig a305 = chip_config(0x03000520), a306 = chip_config(0x03000600), a320 = chip_config(0x03020002), a330 = chip_config(0x03030000);
  for (const ChipConfig& c : {a305, a306, a320, a330}) CHECK(clock_required(c, Clock::Core) && clock_required(c, Clock::Iface) && clock_required(c, Clock::MemIface));
  CHECK(clock_required(a306, Clock::AltMemIface) && clock_required(a306, Clock::Gfx3d) && !clock_required(a306, Clock::Mem));
  CHECK(clock_required(a320, Clock::Mem) && !clock_required(a320, Clock::Gfx3d));
  CHECK(!clock_required(a305, Clock::Mem) && !clock_required(a330, Clock::AltMemIface));
  for (const ChipConfig& c : {a305, a306, a320, a330}) CHECK(!clock_required(c, Clock::Bus));
  CHECK(std::string(clock_name(Clock::AltMemIface)) == "alt_mem_iface" && std::string(clock_name(Clock::Bus)) == "bus");
}

std::vector<uint8_t> opp_bytes(std::initializer_list<std::pair<uint32_t, uint32_t>> rows) {
  std::vector<uint8_t> out;
  for (const auto& [khz, uv] : rows)
    for (const uint32_t v : {khz, uv})
      for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
  return out;
}

void test_operating_points() {
  OperatingPoints points;
  const std::vector<uint8_t> table = opp_bytes({{450000, 1050000}, {320000, 950000}, {200000, 900000}, {27000, 0}});
  CHECK(parse_operating_points_v1(ConstByteView(table.data(), table.size()), &points) == OppStatus::Ok);
  CHECK(points.count == 4 && points.points[0].hertz == 450'000'000 && points.points[0].microvolts == 1050000);
  CHECK(points.fastest() == 450'000'000 && points.slowest() == 27'000'000);
  CHECK(parse_operating_points_v1(ConstByteView(), &points) == OppStatus::NoTable && points.count == 0);
  // Every truncation that is not whole pairs is refused; whole-pair truncations parse fewer points.
  for (size_t n = 1; n < table.size(); ++n) {
    const OppStatus status = parse_operating_points_v1(ConstByteView(table.data(), n), &points);
    CHECK(status == (n % 8 == 0 ? OppStatus::Ok : OppStatus::BadTable));
    if (status == OppStatus::Ok) CHECK(points.count == n / 8);
  }
  // A zero frequency, more than 16 points.
  const std::vector<uint8_t> zero = opp_bytes({{450000, 1}, {0, 2}});
  CHECK(parse_operating_points_v1(ConstByteView(zero.data(), zero.size()), &points) == OppStatus::BadTable && points.count == 0);
  std::vector<uint8_t> many;
  for (int i = 0; i < 17; ++i) {
    const std::vector<uint8_t> one = opp_bytes({{uint32_t(100000 + i), 0}});
    many.insert(many.end(), one.begin(), one.end());
  }
  CHECK(parse_operating_points_v1(ConstByteView(many.data(), many.size()), &points) == OppStatus::BadTable);
  CHECK(parse_operating_points_v1(ConstByteView(many.data(), 16 * 8), &points) == OppStatus::Ok && points.count == 16);
  // Bit flips: never more points than fit, never a 0 Hz point accepted.
  for (size_t i = 0; i < table.size(); ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = table;
      flipped[i] ^= static_cast<uint8_t>(1u << bit);
      if (parse_operating_points_v1(ConstByteView(flipped.data(), flipped.size()), &points) == OppStatus::Ok) {
        CHECK(points.count == 4);
        for (uint32_t p = 0; p < points.count; ++p) CHECK(points.points[p].hertz != 0);
      }
    }
  }
  CHECK(bandwidth_kbps(450'000'000) == 28'800'000);   // 450 MHz * 8 bytes = 3.6 GB/s = 28.8 Gbit/s
  CHECK(bandwidth_kbps(0) == 0 && bandwidth_kbps(~uint64_t{0}) == 0xFFFFFFFFu);
}

void test_protect_table() {
  // 5.4: every entry is the encoding of its range.
  for (uint32_t i = 0; i < kProtectEntries; ++i) {
    const Optional<uint32_t> entry = adreno_cs::protect_entry_old(kProtectRanges[i].first, kProtectRanges[i].count);
    CHECK(entry.has_value() && entry.value() == kProtectTable[i]);
  }
  uint32_t rb_cntl = 0;
  CHECK(adreno_cs::rb_cntl_value(kRingBytes, adreno_cs::kRptrBlockBytes, false, &rb_cntl) && rb_cntl == kRbCntlRing32k);
  CHECK(adreno_cs::cp_debug_value(adreno_cs::Generation::A3xx).value() == kCpDebugValue);
}

void test_generated_tables() {
  CHECK(reg::kRegisterCount == 443);
  CHECK(reg::kRbbmInt0Status == 0x0064 && reg::kRbbmInt0Mask == 0x0063 && reg::kRbbmStatus == 0x0030);
  CHECK(reg::kRbbmIntClearCmd == 0x0061 && reg::kRbbmSwResetCmd == 0x0018 && reg::kCpHwFault == 0x045c && reg::kCpProtectStatus == 0x045f);
  CHECK(reg::kVbifXinHaltCtrl0 == 0x3080 && reg::kVbifXinHaltCtrl1 == 0x3081);
  CHECK(reg::kRbbmPerfctrRbbm1Lo == 0x0094 && reg::kRbbmPerfctrRbbm1Hi == 0x0095);
  CHECK(reg::kCpScratchReg0 == 0x0578 && reg::kCpScratchReg7 == 0x057f);
  CHECK(reg::byte(0x3081) == 0xc204);
  CHECK(pkt::kOpNop == 0x10 && pkt::kEventCacheFlushTs == 0x04);
  CHECK(sizeof(fmt::kFormats) / sizeof(fmt::kFormats[0]) == 188);
  CHECK(int0::kEnabled == 0x0231ef22);
}

}  // namespace

int main() {
  test_chip_table();
  test_compatible();
  test_classes();
  test_vbif();
  test_rbbm_values();
  test_clocks();
  test_operating_points();
  test_protect_table();
  test_generated_tables();
  if (g_failed) {
    printf("AdrenoA3xxCatalogTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxCatalogTest: all passed\n");
  return 0;
}
