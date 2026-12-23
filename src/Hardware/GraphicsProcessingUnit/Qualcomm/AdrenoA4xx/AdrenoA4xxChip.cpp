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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"

namespace hardware::adreno_a4xx {

namespace {

constexpr ChipInfo make(uint32_t chip_id, Part part) {
  ChipInfo c{};
  c.chip_id = chip_id;
  c.part = part;
  c.patch = static_cast<uint8_t>(chip_id);
  const bool a405 = part == Part::A405, a418 = part == Part::A418, a420 = part == Part::A420, a430 = part == Part::A430;
  c.revn = a405 ? 405 : a418 ? 418 : a420 ? 420 : 430;
  c.gmem_bytes = a405 ? 256u * 1024 : a418 ? 512u * 1024 : 1536u * 1024;
  c.uses_ocmem = !a405;
  c.has_ccu = !a405;
  c.sp_count = a405 ? 1 : 4;
  c.protect_slots = (a430 || a418) ? 24 : 16;
  c.vbif = a405 ? VbifTable::A405 : a420 ? VbifTable::A420 : VbifTable::A430;
  c.microcode_bootstrap = !a405;
  c.warm_start = !a405;
  c.sptp_power_rail = a430 || a418;
  c.peak_power_detection = a430 && c.patch == 1;
  c.power_on_fixup = a405 || a420;
  c.top_clock_gating_off = a430 && c.patch < 2;
  c.cp_debug_skip_ib2 = a420;
  c.bootstrap_chicken_bit = !a420;
  c.regfile_sleep = !a420;
  c.idle_clocks_ctl2 = a430;
  c.hlsq_early_cycle = a420;
  c.rb_l1_gating_off = a420;
  c.xpu_protect = !a405;
  c.cp_state_debug_entries = a420 ? 0x14 : 0x34;
  c.dump_sp_gating_off = (a430 && c.patch == 1) || a418;
  c.dump_sp_after_reset = !a430;
  c.dump_a405_ranges = a405;
  c.fast_rate_hz = a405 ? 550'000'000ull : 600'000'000ull;
  return c;
}

constexpr ChipInfo kCatalog[] = {
    make(0x04000500, Part::A405), make(0x04010800, Part::A418), make(0x04020000, Part::A420),
    make(0x04030000, Part::A430), make(0x04030001, Part::A430), make(0x04030002, Part::A430),
};

constexpr bool is_decimal(char c) { return static_cast<uint8_t>(c - '0') < 10; }

constexpr int hex_value(char c) {
  if (is_decimal(c)) return c - '0';
  if (static_cast<uint8_t>(c - 'a') < 6) return c - 'a' + 10;
  if (static_cast<uint8_t>(c - 'A') < 6) return c - 'A' + 10;
  return -1;
}

}  // namespace

const char* part_name(Part part) {
  static constexpr const char* kNames[] = {"A405", "A418", "A420", "A430"};
  const uint8_t index = static_cast<uint8_t>(part);
  return index < 4 ? kNames[index] : "A4xx";
}

ArrayView<const ChipInfo> chip_catalog() { return ArrayView<const ChipInfo>(kCatalog, sizeof(kCatalog) / sizeof(kCatalog[0])); }

const ChipInfo* find_chip(uint32_t chip_id) {
  for (const ChipInfo& chip : chip_catalog())
    if (chip.chip_id == chip_id) return &chip;
  return nullptr;
}

Optional<uint32_t> chip_id_from_compatible(StringView compatible) {
  if (!compatible.starts_with(kCompatiblePrefix)) return Optional<uint32_t>();
  const StringView rest = compatible.substr(kCompatiblePrefix.size());
  // Form 2: exactly eight hex digits are the chip ID itself.
  if (rest.size() == 8) {
    uint32_t id = 0;
    bool all_hex = true;
    for (char c : rest) {
      const int digit = hex_value(c);
      all_hex &= digit >= 0;
      id = (id << 4) | static_cast<uint32_t>(digit & 0xF);
    }
    if (all_hex) return Optional<uint32_t>(id);
  }
  // Form 1: XYZ.W with one decimal digit each for core, major and minor and a decimal patch level of one to three digits.
  if (rest.size() < 5 || rest.size() > 7 || rest[3] != '.') [[unlikely]] return Optional<uint32_t>();
  if (!is_decimal(rest[0]) || !is_decimal(rest[1]) || !is_decimal(rest[2])) [[unlikely]] return Optional<uint32_t>();
  uint32_t patch = 0;
  for (uint64_t i = 4; i < rest.size(); ++i) {
    if (!is_decimal(rest[i])) [[unlikely]] return Optional<uint32_t>();
    patch = patch * 10 + static_cast<uint32_t>(rest[i] - '0');
  }
  if (patch > 0xFF) [[unlikely]] return Optional<uint32_t>();
  const uint32_t core = static_cast<uint32_t>(rest[0] - '0'), major = static_cast<uint32_t>(rest[1] - '0'), minor = static_cast<uint32_t>(rest[2] - '0');
  return Optional<uint32_t>((core << 24) | (major << 16) | (minor << 8) | patch);
}

Optional<uint32_t> chip_id_from_property(ConstByteView property) {
  if (property.size() != 4) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>((uint32_t{property[0]} << 24) | (uint32_t{property[1]} << 16) | (uint32_t{property[2]} << 8) | uint32_t{property[3]});
}

}  // namespace hardware::adreno_a4xx
