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

// Host test of the Navi1x display constants (Navi1x.md section 12, Navi1x.DisplayBoundingBox.md): the set chosen per chip, values of
// every table checked against the companion, step 4's OTG/DPP limits, step 2's rebuilt states (Navi 10 and Navi 12 minimum DCF clock,
// the last state and the extra copy), step 1's DCF rule, step 3's caps and state-count reduction, and the failure paths (Cyan Skillfish,
// too many memory levels, overflowing inputs, maxima of 0); the watermark-range sets of 7.2 step 14 and their Watermarks_t bytes (rows by
// clock domain and set, the untouched rows and padding, the size and set-count checks).
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSmuTables.hpp"

using namespace hardware::amd_navi1x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool state_is(const dml::ClockState& s, uint32_t dcf, uint32_t fabric, uint32_t disp, uint32_t dpp, uint32_t phy, uint32_t soc,
              uint32_t dsc, uint32_t dram_milli) {
  return s.dcfclk_khz == dcf && s.fabricclk_khz == fabric && s.dispclk_khz == disp && s.dppclk_khz == dpp && s.phyclk_khz == phy &&
         s.socclk_khz == soc && s.dscclk_khz == dsc && s.dram_speed_mts_milli == dram_milli;
}

void test_defaults() {
  Optional<DisplayBoundingBox> n10 = display_default_bounding_box(chip_info(Chip::kNavi10));
  Optional<DisplayBoundingBox> n14 = display_default_bounding_box(chip_info(Chip::kNavi14));
  Optional<DisplayBoundingBox> n12 = display_default_bounding_box(chip_info(Chip::kNavi12));
  CHECK(n10.has_value() && n14.has_value() && n12.has_value());
  CHECK(!display_default_bounding_box(chip_info(Chip::kCyanSkillfish)).has_value());
  if (!n10.has_value() || !n14.has_value() || !n12.has_value()) return;
  CHECK(n10->num_states == 5 && n14->num_states == 5 && n12->num_states == 5);
  CHECK(n10->source == DisplayClockSource::kDefaults);
  // IP parameters (section 1), x 1000.
  CHECK(n10->ip_value(dml::IpParam::kNumDsc) == 6000 && n14->ip_value(dml::IpParam::kNumDsc) == 5000);
  CHECK(n10->ip_value(dml::IpParam::kPteGroupSizeBytes) == 2048000 && n14->ip_value(dml::IpParam::kPteGroupSizeBytes) == 0);
  CHECK(n10->ip_value(dml::IpParam::kUnderscanFactor) == 1100 && n10->ip_value(dml::IpParam::kDccSupported) == 1000);
  CHECK(n10->ip_value(dml::IpParam::kLineBufferSizeBits) == 789504000);
  CHECK(n14->ip_value(dml::IpParam::kDpteBufferSizeInPteReqsChroma) == 42000 && n10->ip_value(dml::IpParam::kDpteBufferSizeInPteReqsChroma) == 0);
  CHECK(n10->ip_value(dml::IpParam::kXfcFillBwOverheadPercent) == 10000);
  // Step 4: OTG and DPP from the resource table (Navi 12 uses dcn2_0_ip, 6 and 6).
  CHECK(n10->ip_value(dml::IpParam::kMaxNumOtg) == 6000 && n10->ip_value(dml::IpParam::kMaxNumDpp) == 6000);
  CHECK(n14->ip_value(dml::IpParam::kMaxNumOtg) == 5000 && n14->ip_value(dml::IpParam::kMaxNumDpp) == 5000);
  CHECK(n12->ip_value(dml::IpParam::kMaxNumOtg) == 6000 && n12->ip_value(dml::IpParam::kNumDsc) == 6000);
  // SoC scalars (section 2): one per set.
  CHECK(n10->soc_value(dml::SocValue::kSrExitTimeUs) == 8600 && n14->soc_value(dml::SocValue::kSrExitTimeUs) == 11600 &&
        n12->soc_value(dml::SocValue::kSrExitTimeUs) == 1900);
  CHECK(n12->soc_value(dml::SocValue::kUrgentLatencyUs) == 3000 && n10->soc_value(dml::SocValue::kUrgentLatencyUs) == 4000);
  CHECK(n12->soc_value(dml::SocValue::kDramChannelWidthBytes) == 16000 && n14->soc_value(dml::SocValue::kNumChans) == 8000);
  CHECK(n10->soc_value(dml::SocValue::kDownspreadPercent) == 380 && n12->soc_value(dml::SocValue::kDownspreadPercent) == 500);
  CHECK(n12->soc_value(dml::SocValue::kDummyPstateLatencyUs) == 0 && n10->soc_value(dml::SocValue::kDummyPstateLatencyUs) == 5000);
  CHECK(n12->soc_value(dml::SocValue::kDramClockChangeLatencyUs) == 45000 && n10->soc_value(dml::SocValue::kDramClockChangeLatencyUs) == 404000);
  CHECK(n10->soc_value(dml::SocValue::kNumStates) == 5000);
  // Clock states (section 3): Navi 12 differs only in the memory rate.
  CHECK(state_is(n10->states[0], 560000, 560000, 513000, 513000, 540000, 560000, 171000, 8960000));
  CHECK(state_is(n10->states[3], 1000000, 1000000, 1100000, 1100000, 810000, 1000000, 367000, 16000000));
  CHECK(state_is(n10->states[5], 1200000, 1200000, 1284000, 1284000, 810000, 1200000, 428000, 16000000));
  CHECK(state_is(n12->states[2], 875000, 875000, 734000, 734000, 810000, 875000, 245000, 1670000));
  CHECK(state_is(n14->states[1], 694000, 694000, 642000, 642000, 600000, 694000, 214000, 11104000));
  CHECK(n10->states[6].dcfclk_khz == 0);
  CHECK(display_min_dcfclk_khz(Chip::kNavi12) == 310000 && display_min_dcfclk_khz(Chip::kNavi10) == 506000 &&
        display_min_dcfclk_khz(Chip::kNavi14) == 506000);
}

DisplaySmuClocks both_answers() {
  DisplaySmuClocks smu;
  smu.memory_levels = 4;
  smu.memory_level_khz[0] = 100000;
  smu.memory_level_khz[1] = 500000;
  smu.memory_level_khz[2] = 875000;
  smu.memory_level_khz[3] = 1000000;
  smu.have_maxima = true;
  smu.max_dcfclk_khz = 1200000;   // not below the SoC maximum: step 1 makes it 1199 MHz
  smu.max_socclk_khz = 1200000;
  smu.max_dispclk_khz = 1284000;
  smu.max_phyclk_khz = 810000;
  smu.max_memclk_khz = 1000000;
  return smu;
}

void test_rebuild() {
  Optional<DisplayBoundingBox> box = display_bounding_box(chip_info(Chip::kNavi10), both_answers());
  CHECK(box.has_value());
  if (!box.has_value()) return;
  CHECK(box->source == DisplayClockSource::kRebuilt && box->num_states == 4 && box->soc_value(dml::SocValue::kNumStates) == 4000);
  // Level 0: fabric 108 MHz raised to the 506 MHz minimum.
  CHECK(state_is(box->states[0], 506000, 506000, 1284000, 1284000, 810000, 506000, 428000, 1600000));
  CHECK(state_is(box->states[1], 540000, 540000, 1284000, 1284000, 810000, 540000, 428000, 8000000));
  CHECK(state_is(box->states[2], 945000, 945000, 1284000, 1284000, 810000, 945000, 428000, 14000000));
  // The last state at the SoC maximum and the (step 1) DCF maximum, and its copy.
  CHECK(state_is(box->states[3], 1199000, 1200000, 1284000, 1284000, 810000, 1200000, 428000, 16000000));
  CHECK(state_is(box->states[4], 1199000, 1200000, 1284000, 1284000, 810000, 1200000, 428000, 16000000));
  CHECK(box->states[5].dcfclk_khz == 0 && box->states[8].socclk_khz == 0);   // the defaults past the copy are cleared
  CHECK(box->ip_value(dml::IpParam::kMaxNumOtg) == 6000);

  // Navi 12: the 310 MHz minimum; a DCF maximum below the SoC's stays and caps the DCF clock.
  DisplaySmuClocks smu = both_answers();
  smu.max_dcfclk_khz = 800000;
  box = display_bounding_box(chip_info(Chip::kNavi12), smu);
  CHECK(box.has_value());
  if (!box.has_value()) return;
  CHECK(state_is(box->states[0], 310000, 310000, 1284000, 1284000, 810000, 310000, 428000, 1600000));
  CHECK(box->states[2].dcfclk_khz == 800000 && box->states[2].socclk_khz == 945000);
  CHECK(box->states[3].dcfclk_khz == 800000 && box->states[3].fabricclk_khz == 1200000);

  // Eight levels (the most), the single-level case.
  smu = both_answers();
  smu.memory_levels = 8;
  for (uint32_t i = 0; i < 8; ++i) smu.memory_level_khz[i] = 100000 * (i + 1);
  box = display_bounding_box(chip_info(Chip::kNavi14), smu);
  CHECK(box.has_value() && box->num_states == 8 && box->states[8].dram_speed_mts_milli == 12800000);
  smu.memory_levels = 1;
  box = display_bounding_box(chip_info(Chip::kNavi14), smu);
  CHECK(box.has_value() && box->num_states == 1 && box->states[0].socclk_khz == 1200000 && box->states[1].dcfclk_khz == 1199000);
}

void test_capped() {
  DisplaySmuClocks smu;
  smu.have_maxima = true;
  smu.max_dcfclk_khz = 1000000;
  smu.max_fabricclk_khz = 1000000;
  smu.max_socclk_khz = 1000000;   // DCF equal: step 1 makes it 999 MHz
  smu.max_dispclk_khz = 734000;
  smu.max_dppclk_khz = 1100000;
  smu.max_phyclk_khz = 600000;
  smu.max_dscclk_khz = 367000;
  smu.max_memclk_khz = 0;         // no cap on the memory rate
  Optional<DisplayBoundingBox> box = display_bounding_box(chip_info(Chip::kNavi10), smu);
  CHECK(box.has_value());
  if (!box.has_value()) return;
  CHECK(box->source == DisplayClockSource::kCapped);
  CHECK(state_is(box->states[0], 560000, 560000, 513000, 513000, 540000, 560000, 171000, 8960000));
  CHECK(state_is(box->states[2], 875000, 875000, 734000, 734000, 600000, 875000, 245000, 14000000));
  CHECK(state_is(box->states[3], 999000, 1000000, 734000, 1100000, 600000, 1000000, 367000, 16000000));
  CHECK(state_is(box->states[4], 999000, 1000000, 734000, 1100000, 600000, 1000000, 367000, 16000000));
  // State 4 equals state 3: one state fewer.
  CHECK(box->num_states == 4 && box->soc_value(dml::SocValue::kNumStates) == 4000);

  // Everything at state 0's clocks: states 2 to 4 all drop, 0 and 1 are kept.
  smu = DisplaySmuClocks{};
  smu.have_maxima = true;
  smu.max_dcfclk_khz = 500000;   // below the SoC maximum: kept
  smu.max_fabricclk_khz = 560000;
  smu.max_socclk_khz = 560000;
  smu.max_dispclk_khz = 513000;
  smu.max_dppclk_khz = 513000;
  smu.max_phyclk_khz = 540000;
  smu.max_dscclk_khz = 171000;
  smu.max_memclk_khz = 560000;   // x 16 = 8960 MT/s
  box = display_bounding_box(chip_info(Chip::kNavi10), smu);
  CHECK(box.has_value() && box->num_states == 2);
  if (box.has_value()) {
    CHECK(state_is(box->states[1], 500000, 560000, 513000, 513000, 540000, 560000, 171000, 8960000));
    CHECK(state_is(box->states[5], 500000, 560000, 513000, 513000, 540000, 560000, 171000, 8960000));
  }
  // Navi 12's memory rates stay below that cap and differ, so only the equal top pair (2000 MT/s twice) drops.
  box = display_bounding_box(chip_info(Chip::kNavi12), smu);
  CHECK(box.has_value() && box->num_states == 4);
  if (box.has_value()) CHECK(state_is(box->states[1], 500000, 560000, 513000, 513000, 540000, 560000, 171000, 1324000));

  // Maxima of 0 everywhere: no cap, and a DCF of 0 is not below a SoC of 0, but nothing underflows.
  smu = DisplaySmuClocks{};
  smu.have_maxima = true;
  box = display_bounding_box(chip_info(Chip::kNavi10), smu);
  CHECK(box.has_value() && box->num_states == 5 && box->states[4].dcfclk_khz == 1200000);
}

void test_failures() {
  DisplaySmuClocks smu = both_answers();
  CHECK(!display_bounding_box(chip_info(Chip::kCyanSkillfish), smu).has_value());
  smu.memory_levels = 9;
  CHECK(!display_bounding_box(chip_info(Chip::kNavi10), smu).has_value());
  smu.memory_levels = 0xFFFFFFFFu;
  CHECK(!display_bounding_box(chip_info(Chip::kNavi10), smu).has_value());
  // Memory levels without maxima, or nothing: the defaults.
  smu = both_answers();
  smu.have_maxima = false;
  Optional<DisplayBoundingBox> box = display_bounding_box(chip_info(Chip::kNavi10), smu);
  CHECK(box.has_value() && box->source == DisplayClockSource::kDefaults && box->num_states == 5);
  box = display_bounding_box(chip_info(Chip::kNavi14), DisplaySmuClocks{});
  CHECK(box.has_value() && box->source == DisplayClockSource::kDefaults && box->states[0].dcfclk_khz == 560000);
  // Inputs that overflow 32 bits saturate instead of wrapping.
  smu = both_answers();
  smu.memory_levels = 1;
  smu.memory_level_khz[0] = 0xFFFFFFFFu;
  box = display_bounding_box(chip_info(Chip::kNavi10), smu);
  CHECK(box.has_value() && box->states[0].dram_speed_mts_milli == 0xFFFFFFFFu);
  smu.memory_levels = 2;
  smu.memory_level_khz[1] = 1000000;
  box = display_bounding_box(chip_info(Chip::kNavi10), smu);
  CHECK(box.has_value() && box->states[0].fabricclk_khz == 0xFFFFFFFFu && box->states[0].socclk_khz == 1200000);
}

bool set_is(const DisplayWatermarkSet& s, uint8_t instance, uint16_t min_drain, uint16_t max_drain, uint16_t min_fill, uint16_t max_fill) {
  return s.instance == instance && s.min_drain_mhz == min_drain && s.max_drain_mhz == max_drain && s.min_fill_mhz == min_fill &&
         s.max_fill_mhz == max_fill;
}

uint16_t get16(const std::vector<uint8_t>& b, uint32_t at) { return static_cast<uint16_t>(b.at(at) | (b.at(at + 1) << 8)); }

void test_watermark_ranges() {
  // Four states (100, 500, 875 and 1000 MHz memory): one reader set per state over the memory range of its state.
  Optional<DisplayBoundingBox> box = display_bounding_box(chip_info(Chip::kNavi10), both_answers());
  CHECK(box.has_value());
  if (!box.has_value()) return;
  DisplayWatermarkRanges r = display_watermark_ranges(*box);
  CHECK(r.readers == 4 && r.writers == 1);
  CHECK(set_is(r.reader[0], 0, 0, 0xFFFF, 0, 100));
  CHECK(set_is(r.reader[1], 1, 0, 0xFFFF, 101, 500));
  CHECK(set_is(r.reader[2], 2, 0, 0xFFFF, 501, 875));
  CHECK(set_is(r.reader[3], 3, 0, 0xFFFF, 876, 0xFFFF));
  CHECK(set_is(r.writer[0], 0, 0, 0xFFFF, 0, 0xFFFF));

  // The table: reader i in row DCEFCLK i (DCEF as the clock, memory as UCLK), the writer in row SOCCLK 0 (the other way round).
  std::vector<uint8_t> table(smu::watermarks::kBytes, 0xAA);
  CHECK(display_watermark_table(r, ByteView(table.data(), table.size())));
  const auto row = [](uint32_t domain, uint32_t index) { return (domain * smu::kNumWmRanges + index) * smu::watermark_row::kBytes; };
  namespace wr = smu::watermark_row;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t at = row(smu::wm_clock::kDcefclk, i);
    CHECK(get16(table, at + wr::kMinClock.offset) == 0 && get16(table, at + wr::kMaxClock.offset) == 0xFFFF);
    CHECK(get16(table, at + wr::kMinUclk.offset) == r.reader[i].min_fill_mhz && get16(table, at + wr::kMaxUclk.offset) == r.reader[i].max_fill_mhz);
    CHECK(table[at + wr::kWmSetting.offset] == i && table[at + wr::kPadding.offset] == 0 && table[at + wr::kMmHubPadding.offset] == 0);
  }
  const uint32_t w = row(smu::wm_clock::kSocclk, 0);
  CHECK(get16(table, w + wr::kMinClock.offset) == 0 && get16(table, w + wr::kMaxClock.offset) == 0xFFFF &&
        get16(table, w + wr::kMinUclk.offset) == 0 && get16(table, w + wr::kMaxUclk.offset) == 0xFFFF && table[w + wr::kWmSetting.offset] == 0);
  // Writer rows 1 to 3, the MMHUB padding: zero.
  for (uint32_t at = row(smu::wm_clock::kSocclk, 1); at < row(smu::wm_clock::kDcefclk, 0); ++at) CHECK(table[at] == 0);
  for (uint32_t at = smu::watermarks::kMmHubPadding.offset; at < smu::watermarks::kBytes; ++at) CHECK(table[at] == 0);
  CHECK(row(2, 0) == smu::watermarks::kMmHubPadding.offset);

  // One state: one unconstrained reader set.
  DisplaySmuClocks smu = both_answers();
  smu.memory_levels = 1;
  box = display_bounding_box(chip_info(Chip::kNavi14), smu);
  CHECK(box.has_value() && box->num_states == 1);
  if (box.has_value()) {
    r = display_watermark_ranges(*box);
    CHECK(r.readers == 1 && set_is(r.reader[0], 0, 0, 0xFFFF, 0, 0xFFFF));
  }
  // Eight states: the first four sets, the last open-ended.
  smu = both_answers();
  smu.memory_levels = 8;
  for (uint32_t i = 0; i < 8; ++i) smu.memory_level_khz[i] = 100000 * (i + 1);
  box = display_bounding_box(chip_info(Chip::kNavi14), smu);
  CHECK(box.has_value() && box->num_states == 8);
  if (box.has_value()) {
    r = display_watermark_ranges(*box);
    CHECK(r.readers == 4 && set_is(r.reader[2], 2, 0, 0xFFFF, 201, 300) && set_is(r.reader[3], 3, 0, 0xFFFF, 301, 0xFFFF));
  }
  // Memory clocks beyond 16 bits saturate.
  DisplayBoundingBox big = *display_default_bounding_box(chip_info(Chip::kNavi10));
  big.num_states = 3;
  big.states[0].dram_speed_mts_milli = 0xFFFFFFFFu;
  big.states[1].dram_speed_mts_milli = 0xFFFFFFFFu;
  r = display_watermark_ranges(big);
  CHECK(r.readers == 3 && r.reader[0].max_fill_mhz == 0xFFFF && r.reader[1].min_fill_mhz == 0xFFFF && r.reader[2].min_fill_mhz == 0xFFFF);
  // The defaults (no SMU answer) make sets too.
  r = display_watermark_ranges(*display_default_bounding_box(chip_info(Chip::kNavi10)));
  CHECK(r.readers >= 1 && r.readers <= 4 && r.reader[r.readers - 1].max_fill_mhz == 0xFFFF);
}

void test_watermark_failures() {
  DisplayWatermarkRanges r;
  r.readers = 1;
  std::vector<uint8_t> table(smu::watermarks::kBytes + 1, 0);
  CHECK(!display_watermark_table(r, ByteView(table.data(), table.size())));
  CHECK(!display_watermark_table(r, ByteView(table.data(), smu::watermarks::kBytes - 1)));
  r.readers = 5;
  CHECK(!display_watermark_table(r, ByteView(table.data(), smu::watermarks::kBytes)));
  r.readers = 0;
  r.writers = 5;
  CHECK(!display_watermark_table(r, ByteView(table.data(), smu::watermarks::kBytes)));
  r.writers = 0;
  CHECK(display_watermark_table(r, ByteView(table.data(), smu::watermarks::kBytes)) && table[0] == 0);
}

}  // namespace

int main() {
  test_watermark_ranges();
  test_watermark_failures();
  test_defaults();
  test_rebuild();
  test_capped();
  test_failures();
  if (g_failed != 0) {
    printf("AmdNavi1xDisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDisplayTest: all passed\n");
  return 0;
}
