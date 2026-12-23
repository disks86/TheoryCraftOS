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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFrequency.hpp"

namespace hardware::adreno_a4xx {

namespace {

// Section 4, "Operating points (MHz)", fastest first.
constexpr uint64_t kA405Points[] = {550'000'000, 465'000'000, 400'000'000, 220'000'000, 19'200'000};
constexpr uint64_t kA420Points[] = {600'000'000, 500'000'000, 389'000'000, 300'000'000, 240'000'000, 166'000'000, 27'000'000};
constexpr uint64_t kA430Points[] = {600'000'000, 400'000'000, 300'000'000, 150'000'000, 27'000'000};
constexpr uint64_t kA418Points[] = {600'000'000, 490'000'000, 450'000'000, 367'000'000, 300'000'000, 180'000'000, 27'000'000};
static_assert(sizeof(kA420Points) / sizeof(kA420Points[0]) <= kMaxOperatingPoints && sizeof(kA418Points) / sizeof(kA418Points[0]) <= kMaxOperatingPoints);

uint32_t cell(ConstByteView bytes, uint64_t offset) {
  return (uint32_t{bytes[offset]} << 24) | (uint32_t{bytes[offset + 1]} << 16) | (uint32_t{bytes[offset + 2]} << 8) | uint32_t{bytes[offset + 3]};
}

}  // namespace

const char* opp_source_name(OppSource source) {
  static constexpr const char* kNames[] = {"catalog", "device tree", "catalog (operating-points-v2 not readable)", "catalog (operating-points malformed)"};
  const uint8_t index = static_cast<uint8_t>(source);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

ArrayView<const uint64_t> catalog_operating_points(Part part) {
  switch (part) {
    case Part::A405: return ArrayView<const uint64_t>(kA405Points, sizeof(kA405Points) / sizeof(kA405Points[0]));
    case Part::A418: return ArrayView<const uint64_t>(kA418Points, sizeof(kA418Points) / sizeof(kA418Points[0]));
    case Part::A420: return ArrayView<const uint64_t>(kA420Points, sizeof(kA420Points) / sizeof(kA420Points[0]));
    case Part::A430: return ArrayView<const uint64_t>(kA430Points, sizeof(kA430Points) / sizeof(kA430Points[0]));
  }
  return ArrayView<const uint64_t>(kA420Points, sizeof(kA420Points) / sizeof(kA420Points[0]));
}

void catalog_opp_table(const ChipInfo& chip, OppTable* out) {
  OppTable table;
  for (const uint64_t hz : catalog_operating_points(chip.part)) table.points[table.count++] = OperatingPoint{hz, 0};
  table.source = OppSource::Catalog;
  *out = table;
}

bool parse_operating_points(ConstByteView property, OppTable* out) {
  constexpr uint64_t kPairBytes = 8;
  if (property.size() == 0 || property.size() % kPairBytes != 0) [[unlikely]] return false;
  OppTable table;
  for (uint64_t offset = 0; offset < property.size(); offset += kPairBytes) {
    const uint64_t hz = uint64_t{cell(property, offset)} * 1000;
    const uint32_t microvolts = cell(property, offset + 4);
    if (hz == 0) [[unlikely]] return false;
    // Insert in descending order of rate; a rate already present keeps its first voltage.
    uint32_t at = 0;
    while (at < table.count && table.points[at].hz > hz) ++at;
    if (at < table.count && table.points[at].hz == hz) continue;
    if (table.count == kMaxOperatingPoints) [[unlikely]] return false;
    for (uint32_t i = table.count; i > at; --i) table.points[i] = table.points[i - 1];
    table.points[at] = OperatingPoint{hz, microvolts};
    ++table.count;
  }
  table.source = OppSource::DeviceTree;
  *out = table;
  return true;
}

void build_opp_table(const driver::PlatformDevice& device, const driver::IPlatformBus* bus, const ChipInfo& chip, OppTable* out) {
  catalog_opp_table(chip, out);
  if (!bus) return;
  ConstByteView bytes;
  if (bus->property(device, kOperatingPointsProperty, &bytes)) {
    if (!parse_operating_points(bytes, out)) [[unlikely]] out->source = OppSource::CatalogMalformed;
    return;
  }
  if (bus->property(device, kOperatingPointsV2Property, &bytes)) out->source = OppSource::CatalogV2;
}

uint32_t choose_level(const OppTable& table, uint32_t current, uint32_t busy_permille, uint32_t ceiling) {
  if (table.count == 0) [[unlikely]] return 0;
  const uint32_t slowest = table.count - 1;
  const uint32_t level = current < slowest ? current : slowest;
  const uint32_t cap = ceiling < slowest ? ceiling : slowest;
  uint32_t target = level;
  if (busy_permille > kUpThresholdPermille) {
    target = 0;
  } else if (busy_permille <= kUpThresholdPermille - kDownDifferentialPermille) {
    // The rate at which this load would be (up threshold - down differential / 2) busy; the slowest point at least that fast.
    const uint64_t wanted = table.points[level].hz * busy_permille / (kUpThresholdPermille - kDownDifferentialPermille / 2);
    target = 0;
    for (uint32_t i = slowest + 1; i > 0; --i) {
      if (table.points[i - 1].hz >= wanted) {
        target = i - 1;
        break;
      }
    }
  }
  return target < cap ? cap : target;
}

}  // namespace hardware::adreno_a4xx
