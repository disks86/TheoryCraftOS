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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

namespace {

constexpr ChipInfo kChips[kChipCount] = {
    {Chip::A305, "A305", {0x03000520}, 1, 305, 256 * 1024, 1, false, "a300_pm4.fw", "a300_pfp.fw"},
    {Chip::A305B, "A305B", {0x03000512}, 1, 0, 128 * 1024, 1, true, "a330_pm4.fw", "a330_pfp.fw"},
    {Chip::A306, "A306", {0x03000600}, 1, 307, 128 * 1024, 1, false, "a300_pm4.fw", "a300_pfp.fw"},
    {Chip::A306A, "A306A", {0x03000620}, 1, 308, 128 * 1024, 1, false, "a300_pm4.fw", "a300_pfp.fw"},
    {Chip::A320, "A320", {0x03020000, 0x03020001, 0x03020002}, 3, 320, 512 * 1024, 4, false, "a300_pm4.fw", "a300_pfp.fw"},
    {Chip::A330, "A330", {0x03030000, 0x03030001, 0x03030002}, 3, 330, 1024 * 1024, 4, true, "a330_pm4.fw", "a330_pfp.fw"},
};

using namespace reg;

// 7 step 3, the columns of the table in the orders the document gives.
constexpr RegisterValue kVbifA305[] = {
    {kVbifInRdLimConf0, 0x10101010}, {kVbifInRdLimConf1, 0x10101010}, {kVbifOutRdLimConf0, 0x10101010}, {kVbifOutWrLimConf0, 0x10101010},
    {kVbifDdrOutMaxBurst, 0x00000303}, {kVbifInWrLimConf0, 0x10101010}, {kVbifInWrLimConf1, 0x10101010}, {kVbifGateOffWrreqEn, 0x000000ff},
    {kVbifArbCtl, 0x00000030},        {kVbifOutAxiAoooEn, 0x0000003c}, {kVbifOutAxiAooo, 0x003c003c},
};
constexpr RegisterValue kVbifA320[] = {
    {kVbifInRdLimConf0, 0x10101010}, {kVbifInRdLimConf1, 0x10101010}, {kVbifOutRdLimConf0, 0x10101010}, {kVbifOutWrLimConf0, 0x10101010},
    {kVbifDdrOutMaxBurst, 0x00000303}, {kVbifInWrLimConf0, 0x10101010}, {kVbifInWrLimConf1, 0x10101010}, {kVbifGateOffWrreqEn, 0x000000ff},
    {kVbifArbCtl, 0x00000030},        {kVbifOutAxiAoooEn, 0x0000003c}, {kVbifOutAxiAooo, 0x003c003c},  {kVbifAbitSort, 0x000000ff},
    {kVbifAbitSortConf, 0x000000a4},
};
constexpr RegisterValue kVbifA330v1[] = {
    {kVbifInRdLimConf0, 0x18181818}, {kVbifInRdLimConf1, 0x18181818},  {kVbifOutRdLimConf0, 0x18181818}, {kVbifOutWrLimConf0, 0x18181818},
    {kVbifDdrOutMaxBurst, 0x00000303}, {kVbifInWrLimConf0, 0x18181818}, {kVbifInWrLimConf1, 0x18181818},  {kVbifGateOffWrreqEn, 0x0000003f},
    {kVbifArbCtl, 0x00000030},        {kVbifRoundRobinQosArb, 0x0001}, {kVbifOutAxiAoooEn, 0x0000003f},  {kVbifOutAxiAooo, 0x003f003f},
    {kVbifAbitSort, 0x0001003f},      {kVbifAbitSortConf, 0x000000a4}, {kVbifClkon, 0x00000001},
};
constexpr RegisterValue kVbifA305B[] = {
    {kVbifInRdLimConf0, 0x00181818}, {kVbifInWrLimConf0, 0x00181818}, {kVbifOutRdLimConf0, 0x00000018},
    {kVbifOutWrLimConf0, 0x00000018}, {kVbifDdrOutMaxBurst, 0x00000303}, {kVbifRoundRobinQosArb, 0x0003},
};
constexpr RegisterValue kVbifA306[] = {{kVbifRoundRobinQosArb, 0x0003}, {kVbifOutRdLimConf0, 0x0000000a}, {kVbifOutWrLimConf0, 0x0000000a}};
constexpr RegisterValue kVbifA306A[] = {{kVbifRoundRobinQosArb, 0x0003}, {kVbifOutRdLimConf0, 0x00000010}, {kVbifOutWrLimConf0, 0x00000010}};
constexpr RegisterValue kVbifA330v2[] = {
    {kVbifAbitSort, 0x0001003f}, {kVbifAbitSortConf, 0x000000a4}, {kVbifGateOffWrreqEn, 0x0000003f}, {kVbifDdrOutMaxBurst, 0x00000303},
    {kVbifRoundRobinQosArb, 0x0003},
};

template <uint64_t N>
ArrayView<const RegisterValue> view(const RegisterValue (&values)[N]) {
  return ArrayView<const RegisterValue>(values, N);
}

// One decimal digit, or -1.
int digit(char c) { return static_cast<uint32_t>(c - '0') < 10 ? c - '0' : -1; }
int hex_digit(char c) {
  if (static_cast<uint32_t>(c - '0') < 10) return c - '0';
  if (static_cast<uint32_t>(c - 'a') < 6) return c - 'a' + 10;
  if (static_cast<uint32_t>(c - 'A') < 6) return c - 'A' + 10;
  return -1;
}

uint32_t be32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} << 24 | uint32_t{bytes[at + 1]} << 16 | uint32_t{bytes[at + 2]} << 8 | uint32_t{bytes[at + 3]};
}

}  // namespace

ArrayView<const ChipInfo> chip_table() { return ArrayView<const ChipInfo>(kChips, kChipCount); }

const ChipInfo* find_chip(uint32_t chip_id) {
  for (const ChipInfo& info : chip_table()) {
    for (uint32_t i = 0; i < info.chip_id_count; ++i)
      if (info.chip_ids[i] == chip_id) return &info;
  }
  return nullptr;
}

const ChipInfo& chip_info(Chip chip) { return kChips[static_cast<uint8_t>(chip) < kChipCount ? static_cast<uint8_t>(chip) : 0]; }

Optional<uint32_t> chip_id_from_compatible(StringView compatible) {
  StringView rest;
  if (compatible.starts_with("qcom,adreno-")) rest = compatible.without_prefix(12);
  else if (compatible.starts_with("amd,imageon-")) rest = compatible.without_prefix(12);
  else return Optional<uint32_t>();
  // "XYZ.W": three single digits, a dot, a decimal patch.
  if (rest.size() >= 5 && rest[3] == '.') {
    const int core = digit(rest[0]), major = digit(rest[1]), minor = digit(rest[2]);
    uint64_t patch = 0;
    if (core < 0 || major < 0 || minor < 0 || !rest.without_prefix(4).parse_uint(&patch) || patch > 0xff) [[unlikely]] return Optional<uint32_t>();
    return Optional<uint32_t>(uint32_t(core) << 24 | uint32_t(major) << 16 | uint32_t(minor) << 8 | uint32_t(patch));
  }
  // "XXXXXXXX": the chip ID in hex (qcom,adreno- form only).
  if (rest.size() == 8 && compatible.starts_with("qcom,")) {
    uint32_t value = 0;
    for (const char c : rest) {
      const int d = hex_digit(c);
      if (d < 0) [[unlikely]] return Optional<uint32_t>();
      value = value << 4 | uint32_t(d);
    }
    return Optional<uint32_t>(value);
  }
  return Optional<uint32_t>();
}

bool is_generic_compatible(StringView compatible) {
  return compatible.equals("qcom,adreno") || compatible.equals("qcom,adreno-3xx") || compatible.equals("amd,imageon") || compatible.equals("qcom,kgsl-3d0");
}

Optional<uint32_t> chip_id_of(const driver::PlatformDevice& device, ConstByteView chipid_property) {
  for (uint32_t i = 0; i < device.compatible_count; ++i) {
    const Optional<uint32_t> id = chip_id_from_compatible(device.compatible[i].view());
    if (id.has_value()) return id;
  }
  if (chipid_property.size() == 4) return Optional<uint32_t>(be32(chipid_property, 0));
  return Optional<uint32_t>();
}

ChipConfig chip_config(uint32_t chip_id) {
  ChipConfig config;
  config.info = find_chip(chip_id);
  config.chip_id = config.info ? chip_id : 0;
  return config;
}

ArrayView<const RegisterValue> vbif_sequence(const ChipConfig& chip) {
  if (!chip.valid()) [[unlikely]] return ArrayView<const RegisterValue>();
  switch (chip.chip()) {
    case Chip::A305: return view(kVbifA305);
    case Chip::A305B: return view(kVbifA305B);
    case Chip::A306: return view(kVbifA306);
    case Chip::A306A: return view(kVbifA306A);
    case Chip::A320: return view(kVbifA320);
    case Chip::A330: return chip.a330v2() ? view(kVbifA330v2) : view(kVbifA330v1);
  }
  return ArrayView<const RegisterValue>();
}

Optional<uint32_t> rbbm_clock_ctl(const ChipConfig& chip) {
  if (!chip.valid()) [[unlikely]] return Optional<uint32_t>();
  switch (chip.chip()) {
    case Chip::A305: return Optional<uint32_t>();
    case Chip::A305B:
    case Chip::A306:
    case Chip::A306A: return Optional<uint32_t>(0xaaaaaaaau);
    case Chip::A320: return Optional<uint32_t>(0xbfffffffu);
    case Chip::A330: return Optional<uint32_t>(chip.a330v2() ? 0xaaaaaaaau : 0xbffcffffu);
  }
  return Optional<uint32_t>();
}

Optional<uint32_t> rbbm_gpr0_ctl(const ChipConfig& chip) {
  if (!chip.valid() || !chip.a330()) return Optional<uint32_t>();
  return Optional<uint32_t>(chip.a330v2() ? 0x05515455u : 0u);
}

uint32_t queue_thresholds(const ChipConfig& chip) {
  return chip.valid() && (chip.chip() == Chip::A330 || chip.chip() == Chip::A305B) ? 0x003e2008u : 0x000e0602u;
}

uint32_t vbif_halt_mask(const ChipConfig& chip) { return chip.valid() && chip.a306_family() ? 0x7u : 0x3fu; }

const char* clock_name(Clock clock) {
  static constexpr const char* kNames[] = {"core", "iface", "mem", "mem_iface", "alt_mem_iface", "gfx3d", "bus"};
  const uint8_t i = static_cast<uint8_t>(clock);
  return i < static_cast<uint8_t>(Clock::Count) ? kNames[i] : "?";
}

bool clock_required(const ChipConfig& chip, Clock clock) {
  if (!chip.valid()) [[unlikely]] return false;
  switch (clock) {
    case Clock::Core:
    case Clock::Iface:
    case Clock::MemIface: return true;
    case Clock::Mem: return chip.chip() == Chip::A320;
    case Clock::AltMemIface:
    case Clock::Gfx3d: return chip.a306_family();
    case Clock::Bus:
    case Clock::Count: return false;
  }
  return false;
}

uint64_t OperatingPoints::fastest() const {
  uint64_t best = 0;
  for (uint32_t i = 0; i < count; ++i) best = points[i].hertz > best ? points[i].hertz : best;
  return best;
}

uint64_t OperatingPoints::slowest() const {
  uint64_t best = count ? points[0].hertz : 0;
  for (uint32_t i = 1; i < count; ++i) best = points[i].hertz < best ? points[i].hertz : best;
  return best;
}

OppStatus parse_operating_points_v1(ConstByteView property, OperatingPoints* out) {
  *out = OperatingPoints();
  if (property.empty()) return OppStatus::NoTable;
  if (property.size() % 8 != 0 || property.size() / 8 > kMaxOperatingPoints) [[unlikely]] return OppStatus::BadTable;
  for (uint64_t at = 0; at < property.size(); at += 8) {
    const uint32_t khz = be32(property, at);
    if (khz == 0) [[unlikely]] {
      *out = OperatingPoints();
      return OppStatus::BadTable;
    }
    out->points[out->count].hertz = uint64_t{khz} * 1000;
    out->points[out->count].microvolts = be32(property, at + 4);
    ++out->count;
  }
  return OppStatus::Ok;
}

uint32_t bandwidth_kbps(uint64_t core_hz) {
  // rate * 8 bytes/s = rate * 64 bits/s.
  const uint64_t kbps = core_hz / 1000 * 64;
  return kbps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(kbps);
}

}  // namespace hardware::adreno_a3xx
