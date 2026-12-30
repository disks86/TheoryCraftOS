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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSmuTables.hpp"

namespace hardware::amd_navi1x {

namespace {

static_assert(dml::kDefaultStatesNavi10 <= kDisplayMaxClockStates && dml::kDefaultStatesNavi14 <= kDisplayMaxClockStates &&
                  dml::kDefaultStatesNavi12 <= kDisplayMaxClockStates,
              "default clock states fit");

constexpr uint32_t kMhzKhz = 1000;
constexpr uint32_t kUnity = 1000;   // the x 1000 scale of the generated values

constexpr uint32_t idx(dml::IpParam p) { return static_cast<uint32_t>(p); }
constexpr uint32_t idx(dml::SocValue v) { return static_cast<uint32_t>(v); }

constexpr uint32_t cap(uint32_t value, uint32_t maximum) {
  // Step 3: a maximum of 0 is no cap.
  return maximum != 0 && value > maximum ? maximum : value;
}

constexpr uint32_t clamp_u32(uint64_t value) { return value > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(value); }

bool same_clocks(const dml::ClockState& a, const dml::ClockState& b) {
  return a.dcfclk_khz == b.dcfclk_khz && a.fabricclk_khz == b.fabricclk_khz && a.dispclk_khz == b.dispclk_khz &&
         a.dppclk_khz == b.dppclk_khz && a.phyclk_khz == b.phyclk_khz && a.socclk_khz == b.socclk_khz &&
         a.dscclk_khz == b.dscclk_khz && a.dram_speed_mts_milli == b.dram_speed_mts_milli;
}

// Step 2: one state per memory level, the last one at the SoC and DCF maxima, then the extra copy of the highest.
void rebuild(DisplayBoundingBox& box, const DisplaySmuClocks& smu, uint32_t max_dcf_khz, uint32_t min_dcf_khz) {
  const uint32_t n = smu.memory_levels;
  for (uint32_t i = 0; i < n; ++i) {
    const uint64_t level = smu.memory_level_khz[i];
    dml::ClockState s;
    // dram_speed_mts = level kHz x 16 / 1000; in thousandths of MT/s that is level x 16.
    s.dram_speed_mts_milli = clamp_u32(level * 16);
    // fabric MHz = level kHz x 1080 / 10^6, in kHz: level x 1080 / 1000.
    const uint32_t fabric = clamp_u32(level * 1080 / 1000);
    s.fabricclk_khz = fabric > min_dcf_khz ? fabric : min_dcf_khz;
    s.socclk_khz = s.fabricclk_khz < smu.max_socclk_khz ? s.fabricclk_khz : smu.max_socclk_khz;
    s.dcfclk_khz = s.fabricclk_khz < max_dcf_khz ? s.fabricclk_khz : max_dcf_khz;
    s.dispclk_khz = smu.max_dispclk_khz;
    s.dppclk_khz = smu.max_dispclk_khz;
    s.dscclk_khz = smu.max_dispclk_khz / 3;
    s.phyclk_khz = smu.max_phyclk_khz;
    box.states[i] = s;
  }
  dml::ClockState& last = box.states[n - 1];
  last.socclk_khz = smu.max_socclk_khz;
  last.fabricclk_khz = smu.max_socclk_khz;
  last.dcfclk_khz = max_dcf_khz;
  box.states[n] = last;
  for (uint32_t i = n + 1; i < kDisplayMaxClockStates; ++i) box.states[i] = dml::ClockState{};
  box.num_states = n;
}

// Step 3: every clock of every default state capped at its maximum, then the equal top states dropped (states 0 and 1 kept).
void cap_defaults(DisplayBoundingBox& box, const DisplaySmuClocks& smu, uint32_t max_dcf_khz) {
  const uint32_t dram_cap = clamp_u32(uint64_t(smu.max_memclk_khz) * 16);
  for (uint32_t i = 0; i <= box.num_states; ++i) {
    dml::ClockState& s = box.states[i];
    s.dcfclk_khz = cap(s.dcfclk_khz, max_dcf_khz);
    s.fabricclk_khz = cap(s.fabricclk_khz, smu.max_fabricclk_khz);
    s.dispclk_khz = cap(s.dispclk_khz, smu.max_dispclk_khz);
    s.dppclk_khz = cap(s.dppclk_khz, smu.max_dppclk_khz);
    s.phyclk_khz = cap(s.phyclk_khz, smu.max_phyclk_khz);
    s.socclk_khz = cap(s.socclk_khz, smu.max_socclk_khz);
    s.dscclk_khz = cap(s.dscclk_khz, smu.max_dscclk_khz);
    s.dram_speed_mts_milli = cap(s.dram_speed_mts_milli, dram_cap);
  }
  const uint32_t top = box.num_states;
  for (uint32_t i = top < 3 ? 0 : top - 1; i > 1; --i) {
    if (same_clocks(box.states[i], box.states[i - 1])) --box.num_states;
  }
}

}  // namespace

uint32_t display_min_dcfclk_khz(Chip chip) { return (chip == Chip::kNavi12 ? 310u : 506u) * kMhzKhz; }

Optional<DisplayBoundingBox> display_default_bounding_box(const ChipInfo& chip) {
  const int64_t* ip = nullptr;
  const int64_t* soc = nullptr;
  const dml::ClockState* states = nullptr;
  uint32_t count = 0;
  switch (chip.chip) {
    case Chip::kNavi10:
      ip = dml::kIpNavi10, soc = dml::kSocNavi10, states = dml::kDefaultClockStatesNavi10, count = dml::kDefaultStatesNavi10;
      break;
    case Chip::kNavi14:
      ip = dml::kIpNavi14, soc = dml::kSocNavi14, states = dml::kDefaultClockStatesNavi14, count = dml::kDefaultStatesNavi14;
      break;
    case Chip::kNavi12:
      ip = dml::kIpNavi10, soc = dml::kSocNavi12, states = dml::kDefaultClockStatesNavi12, count = dml::kDefaultStatesNavi12;
      break;
    case Chip::kCyanSkillfish:
      return {};   // DCN 2.0.3: no constants in the document (status file)
  }
  DisplayBoundingBox box;
  for (uint32_t i = 0; i < dml::kIpParams; ++i) box.ip[i] = ip[i];
  for (uint32_t i = 0; i < dml::kSocValues; ++i) box.soc[i] = soc[i];
  for (uint32_t i = 0; i < count; ++i) box.states[i] = states[i];
  const int64_t declared = box.soc[idx(dml::SocValue::kNumStates)] / kUnity;
  // The generated tables list num_states states plus the extra copy of the highest.
  box.num_states = declared > 0 && uint64_t(declared) < count ? uint32_t(declared) : count - 1;
  // Step 4: the library's OTG and DPP limits are the resource counts of section 12.
  box.ip[idx(dml::IpParam::kMaxNumOtg)] = int64_t(chip.display.timing_generators) * kUnity;
  box.ip[idx(dml::IpParam::kMaxNumDpp)] = int64_t(chip.display.pipes) * kUnity;
  box.source = DisplayClockSource::kDefaults;
  return box;
}

Optional<DisplayBoundingBox> display_bounding_box(const ChipInfo& chip, const DisplaySmuClocks& smu) {
  if (smu.memory_levels > kDisplayMaxMemoryLevels) [[unlikely]] return {};
  Optional<DisplayBoundingBox> defaults = display_default_bounding_box(chip);
  if (!defaults.has_value()) [[unlikely]] return {};
  DisplayBoundingBox box = *defaults;
  // Step 1: a DCF maximum not below the SoC maximum is replaced by the SoC maximum less 1 MHz.
  uint32_t max_dcf = smu.max_dcfclk_khz;
  if (smu.have_maxima && max_dcf >= smu.max_socclk_khz && smu.max_socclk_khz >= kMhzKhz) max_dcf = smu.max_socclk_khz - kMhzKhz;
  if (smu.have_maxima && smu.memory_levels != 0) {
    rebuild(box, smu, max_dcf, display_min_dcfclk_khz(chip.chip));
    box.source = DisplayClockSource::kRebuilt;
  } else if (smu.have_maxima) {
    cap_defaults(box, smu, max_dcf);
    box.source = DisplayClockSource::kCapped;
  }
  box.soc[idx(dml::SocValue::kNumStates)] = int64_t(box.num_states) * kUnity;
  return box;
}

// ------------------------------------------------------------------------------------------------------------------------- watermarks

namespace {

// dram_speed_mts / 16 in MHz, from thousandths of MT/s, truncated as the reference's conversion to u16 does.
uint16_t fill_mhz(uint32_t dram_speed_mts_milli) {
  const uint32_t mhz = dram_speed_mts_milli / 16000;
  return mhz > 0xFFFF ? uint16_t{0xFFFF} : static_cast<uint16_t>(mhz);
}

void put16(ByteView row, const smu::TableField& field, uint16_t value) {
  row[field.offset] = static_cast<uint8_t>(value);
  row[field.offset + 1] = static_cast<uint8_t>(value >> 8);
}

}  // namespace

DisplayWatermarkRanges display_watermark_ranges(const DisplayBoundingBox& box) {
  DisplayWatermarkRanges r;
  const DisplayWatermarkSet unconstrained{0, kWmUnconstrainedMin, kWmUnconstrainedMax, kWmUnconstrainedMin, kWmUnconstrainedMax};
  if (box.num_states <= 1) {
    r.reader[0] = unconstrained;
    r.readers = 1;
  } else {
    const uint32_t sets = box.num_states < kWmMaxSets ? box.num_states : kWmMaxSets;
    for (uint32_t i = 0; i < sets; ++i) {
      DisplayWatermarkSet& set = r.reader[i];
      set.instance = static_cast<uint8_t>(i);
      set.min_drain_mhz = kWmUnconstrainedMin;
      set.max_drain_mhz = kWmUnconstrainedMax;
      const uint16_t previous = i == 0 ? uint16_t{0} : fill_mhz(box.states[i - 1].dram_speed_mts_milli);
      set.min_fill_mhz = i == 0 ? uint16_t{0} : static_cast<uint16_t>(previous == 0xFFFF ? 0xFFFF : previous + 1);
      set.max_fill_mhz = fill_mhz(box.states[i].dram_speed_mts_milli);
    }
    r.reader[0].min_fill_mhz = kWmUnconstrainedMin;
    r.reader[sets - 1].max_fill_mhz = kWmUnconstrainedMax;
    r.readers = sets;
  }
  r.writer[0] = unconstrained;
  r.writers = 1;
  return r;
}

bool display_watermark_table(const DisplayWatermarkRanges& ranges, ByteView out) {
  static_assert(smu::watermarks::kWatermarkRow.elements == smu::wm_clock::kCount * smu::kNumWmRanges, "two clock domains of NUM_WM_RANGES rows");
  static_assert(smu::watermarks::kWatermarkRow.bytes == smu::watermarks::kWatermarkRow.elements * smu::watermark_row::kBytes, "row size");
  if (out.size() != smu::watermarks::kBytes || ranges.readers > smu::kNumWmRanges || ranges.writers > smu::kNumWmRanges) [[unlikely]] {
    return false;
  }
  out.fill(0);
  const auto row = [&out](uint32_t domain, uint32_t index) {
    const uint32_t at = smu::watermarks::kWatermarkRow.offset + (domain * smu::kNumWmRanges + index) * smu::watermark_row::kBytes;
    return out.subview(at, smu::watermark_row::kBytes);
  };
  namespace wr = smu::watermark_row;
  for (uint32_t i = 0; i < ranges.readers; ++i) {
    const DisplayWatermarkSet& set = ranges.reader[i];
    ByteView r = row(smu::wm_clock::kDcefclk, i);
    put16(r, wr::kMinClock, set.min_drain_mhz);
    put16(r, wr::kMaxClock, set.max_drain_mhz);
    put16(r, wr::kMinUclk, set.min_fill_mhz);
    put16(r, wr::kMaxUclk, set.max_fill_mhz);
    r[wr::kWmSetting.offset] = set.instance;
  }
  for (uint32_t i = 0; i < ranges.writers; ++i) {
    const DisplayWatermarkSet& set = ranges.writer[i];
    ByteView r = row(smu::wm_clock::kSocclk, i);
    put16(r, wr::kMinClock, set.min_fill_mhz);
    put16(r, wr::kMaxClock, set.max_fill_mhz);
    put16(r, wr::kMinUclk, set.min_drain_mhz);
    put16(r, wr::kMaxUclk, set.max_drain_mhz);
    r[wr::kWmSetting.offset] = set.instance;
  }
  return true;
}

}  // namespace hardware::amd_navi1x
