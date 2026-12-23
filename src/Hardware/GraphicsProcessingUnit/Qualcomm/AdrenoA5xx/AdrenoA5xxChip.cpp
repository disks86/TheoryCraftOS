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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"

namespace hardware::adreno_a5xx {

const ChipInfo* find_chip(uint32_t chip_id) {
  for (const ChipInfo& chip : kChips) {
    for (uint8_t i = 0; i < chip.chip_id_count; ++i)
      if (chip.chip_ids[i] == chip_id) return &chip;
  }
  return nullptr;
}

const char* chip_name(ChipKind kind) {
  static constexpr const char* kNames[] = {"A505", "A506", "A508", "A509", "A510", "A512", "A530", "A540"};
  const uint8_t index = static_cast<uint8_t>(kind);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "A5xx";
}

namespace {

constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }

int hex_value(char c) {
  if (is_digit(c)) return c - '0';
  const char lower = static_cast<char>(c | 0x20);
  if (static_cast<uint8_t>(lower - 'a') < 6) return lower - 'a' + 10;
  return -1;
}

}  // namespace

Optional<uint32_t> chip_id_from_compatible(StringView compatible) {
  static constexpr StringView kPrefix = "qcom,adreno-";
  if (!compatible.starts_with(kPrefix)) return Optional<uint32_t>();
  const StringView rest = compatible.without_prefix(kPrefix.size());
  // "%08x": eight hex digits and nothing else.
  if (rest.size() == 8 && rest.find('.') == StringView::npos) {
    uint32_t value = 0;
    for (char c : rest) {
      const int digit = hex_value(c);
      if (digit < 0) [[unlikely]] return Optional<uint32_t>();
      value = (value << 4) | static_cast<uint32_t>(digit);
    }
    return Optional<uint32_t>(value);
  }
  // "XYZ.W": three decimal digits, a dot, a decimal patch level.
  if (rest.size() < 5 || rest.size() > 7 || rest[3] != '.') [[unlikely]] return Optional<uint32_t>();
  if (!is_digit(rest[0]) || !is_digit(rest[1]) || !is_digit(rest[2])) [[unlikely]] return Optional<uint32_t>();
  uint32_t patch = 0;
  for (char c : rest.without_prefix(4)) {
    if (!is_digit(c)) [[unlikely]] return Optional<uint32_t>();
    patch = patch * 10 + static_cast<uint32_t>(c - '0');
  }
  if (patch > 0xff) [[unlikely]] return Optional<uint32_t>();
  const uint32_t core = static_cast<uint32_t>(rest[0] - '0'), major = static_cast<uint32_t>(rest[1] - '0'), minor = static_cast<uint32_t>(rest[2] - '0');
  return Optional<uint32_t>((core << 24) | (major << 16) | (minor << 8) | patch);
}

Optional<uint32_t> chip_id_from_property(ConstByteView property) {
  if (property.size() != 4) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>((uint32_t{property[0]} << 24) | (uint32_t{property[1]} << 16) | (uint32_t{property[2]} << 8) | property[3]);
}

Optional<OperatingPoint> fast_rate(ArrayView<const OperatingPoint> opps, uint32_t bin_mask) {
  Optional<OperatingPoint> best;
  for (const OperatingPoint& opp : opps) {
    if (!opp_enabled(opp, bin_mask)) continue;
    if (!best.has_value() || opp.hz > best.value().hz) best = Optional<OperatingPoint>(opp);
  }
  return best;
}

uint32_t millivolts_at(ArrayView<const OperatingPoint> opps, uint32_t bin_mask, uint64_t hz) {
  for (const OperatingPoint& opp : opps)
    if (opp_enabled(opp, bin_mask) && opp.hz == hz) return opp.microvolt / 1000;
  return 0;
}

namespace {

struct SocHbb {
  const char* machine;
  uint8_t hbb;
};
// Section 9: 14 for MSM8937, MSM8953, SDM450, SDM630/632/636/660 and SDA660; 15 for MSM8996, APQ8096 and MSM8998; MSM8956 and MSM8976 are
// listed without one.
constexpr SocHbb kSocHbb[] = {
    {"qcom,msm8937", 14}, {"qcom,msm8953", 14}, {"qcom,sdm450", 14}, {"qcom,sdm630", 14}, {"qcom,sdm632", 14}, {"qcom,sdm636", 14},
    {"qcom,sdm660", 14},  {"qcom,sda660", 14},  {"qcom,msm8996", 15}, {"qcom,apq8096", 15}, {"qcom,msm8998", 15}, {"qcom,msm8956", 0},
    {"qcom,msm8976", 0},
};

}  // namespace

uint8_t soc_highest_bank_bit(StringView machine) {
  for (const SocHbb& soc : kSocHbb)
    if (machine.equals(StringView(soc.machine))) return soc.hbb;
  return 0;
}

Optional<uint8_t> highest_bank_bit(StringView machine, uint8_t smem_hbb) {
  // RB_MODE_CNTL, TPL1_MODE_CNTL and UCHE_DBG_ECO_CNTL_2 hold hbb - 13 in a 2-bit field: 13 to 16 is the range the hardware can take.
  if (smem_hbb >= 13 && smem_hbb <= 16) return Optional<uint8_t>(smem_hbb);
  const uint8_t soc = soc_highest_bank_bit(machine);
  if (soc < 13) [[unlikely]] return Optional<uint8_t>();
  return Optional<uint8_t>(soc);
}

}  // namespace hardware::adreno_a5xx
