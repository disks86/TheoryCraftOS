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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t bits(uint32_t value, uint32_t high, uint32_t low) { return (value >> low) & ((1u << (high - low + 1u)) - 1u); }

constexpr uint8_t kWidthCode[4] = {8, 16, 32, 0};   // 0/1/2 = x8/x16/x32; 3 is not defined

DimmInfo dimm(uint32_t size_field, uint32_t size_unit_gbit, uint32_t width_field, uint32_t ranks_field) {
  DimmInfo d;
  if (size_field == 0) return d;
  d.size_gbit = uint16_t(size_field * size_unit_gbit);
  d.width = kWidthCode[width_field & 3u];
  d.ranks = uint8_t(ranks_field + 1u);
  return d;
}

bool skylake_class(const DisplayInfo& info) {
  return info.platform == Platform::Skylake || info.platform == Platform::KabyLake || info.platform == Platform::CoffeeLake ||
         info.platform == Platform::CometLake;
}
bool broxton_class(const DisplayInfo& info) { return info.platform == Platform::Broxton || info.platform == Platform::GeminiLake; }

}  // namespace

const char* memory_status_name(MemoryStatus status) {
  switch (status) {
    case MemoryStatus::Ok: return "ok";
    case MemoryStatus::NotSupported: return "not supported on this platform";
    case MemoryStatus::PcodeFailed: return "pcode read failed";
    case MemoryStatus::Undecodable: return "memory information could not be decoded";
    case MemoryStatus::OutOfRange: return "more points than the interface can name";
    case MemoryStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

ChannelInfo decode_mad_dimm(uint8_t version, uint32_t value) {
  ChannelInfo ch;
  if (version == 11) {
    ch.l = dimm(bits(value, 6, 0), 4, bits(value, 8, 7), bits(value, 10, 9));
    ch.s = dimm(bits(value, 22, 16), 4, bits(value, 25, 24), bits(value, 27, 26));
  } else {
    ch.l = dimm(bits(value, 5, 0), 8, bits(value, 9, 8), bits(value, 10, 10));
    ch.s = dimm(bits(value, 21, 16), 8, bits(value, 25, 24), bits(value, 26, 26));
  }
  if (!ch.populated()) return ch;
  const bool two = ch.l.ranks == 2 || ch.s.ranks == 2;
  const bool both_single = ch.l.ranks == 1 && ch.s.ranks == 1;
  ch.ranks = (two | both_single) ? 2 : 1;
  ch.is_16gb = ch.l.is_16gb() || ch.s.is_16gb();
  return ch;
}

DramType decode_mad_inter_channel(uint32_t value) {
  constexpr DramType kTypes[4] = {DramType::Ddr4, DramType::Ddr3, DramType::Lpddr3, DramType::Lpddr4};
  return kTypes[value & 3u];
}

DramType decode_pcode_dram_type(uint8_t version, uint32_t field) {
  if (version == 11) {
    constexpr DramType kIcl[4] = {DramType::Ddr4, DramType::Ddr3, DramType::Lpddr3, DramType::Lpddr4};
    return field < 4 ? kIcl[field] : DramType::Unknown;
  }
  constexpr DramType kTgl[6] = {DramType::Ddr4, DramType::Ddr5, DramType::Lpddr5, DramType::Lpddr4, DramType::Ddr3, DramType::Lpddr3};
  return field < 6 ? kTgl[field] : DramType::Unknown;
}

DramType decode_mtl_dram_type(uint32_t field) {
  if (field == 8) return DramType::Gddr;
  if (field == 9) return DramType::GddrEcc;
  return decode_pcode_dram_type(12, field);
}

DunitInfo decode_bxt_dunit(uint32_t value) {
  DunitInfo d;
  if (value == 0xFFFFFFFFu) return d;
  d.present = true;
  const uint32_t ranks = bits(value, 1, 0);
  d.ranks = ranks == 1 ? 1 : ranks == 3 ? 2 : 0;
  d.width = uint8_t(8u << bits(value, 5, 4));
  constexpr uint8_t kSizes[8] = {4, 6, 8, 12, 16, 0, 0, 0};
  d.device_gbit = kSizes[bits(value, 8, 6)];
  constexpr DramType kTypes[8] = {DramType::Ddr3, DramType::Lpddr3, DramType::Lpddr4, DramType::Unknown,
                                  DramType::Ddr4, DramType::Unknown, DramType::Unknown, DramType::Unknown};
  d.type = kTypes[bits(value, 24, 22)];
  return d;
}

QgvPoint decode_pcode_qgv_point(uint32_t data0, uint32_t data1) {
  QgvPoint p;
  p.dclk_mhz = qgv_dclk_mhz(bits(data0, 15, 0));
  p.t_rp = uint16_t(bits(data0, 23, 16));
  p.t_rcd = uint16_t(bits(data0, 31, 24));
  p.t_rdpre = uint16_t(bits(data1, 7, 0));
  p.t_ras = uint16_t(bits(data1, 15, 8));
  p.t_rc = uint16_t(p.t_rp + p.t_ras);
  return p;
}

QgvPoint decode_mtl_qgv_point(uint32_t low, uint32_t high) {
  QgvPoint p;
  p.dclk_mhz = qgv_dclk_mhz(reg::kMtlDclkMask.take(low));
  p.t_rp = uint16_t(reg::kMtlTrpMask.take(low));
  p.t_rcd = uint16_t(reg::kMtlTrcdMask.take(low));
  p.t_rdpre = uint16_t(reg::kMtlTrdpreMask.take(high));
  p.t_ras = uint16_t(reg::kMtlTrasMask.take(high));
  p.t_rc = uint16_t(p.t_rp + p.t_ras);
  return p;
}

QgvPoint decode_dg1_qgv_point(uint32_t perf_status, uint32_t bios_data, uint32_t tc_pre_low, uint32_t tc_pre_high) {
  QgvPoint p;
  // QCLK ratio [9:2] in units of the reference [10]: 6 x 16.666 MHz (100 MHz) or 8 x 16.666 MHz (133 MHz); gear 2 [16] doubles it.
  uint32_t ratio = bits(perf_status, 9, 2) * ((perf_status & (1u << 10)) ? 6u : 8u);
  if (bios_data & (1u << 16)) ratio *= 2u;
  p.dclk_mhz = qgv_dclk_mhz(ratio);
  p.t_rp = uint16_t(bits(tc_pre_low, 6, 0));
  p.t_rdpre = uint16_t(bits(tc_pre_low, 16, 11));
  p.t_rcd = uint16_t(bits(tc_pre_high, 15, 9));
  p.t_ras = uint16_t(bits(tc_pre_high, 8, 1));
  p.t_rc = uint16_t(p.t_rp + p.t_ras);
  return p;
}

uint16_t WmLatency::max_from(uint8_t from) const {
  uint16_t best = 0;
  const uint8_t n = levels > 8 ? 8 : levels;
  for (uint8_t i = from; i < n; ++i) best = us[i] > best ? us[i] : best;
  return best;
}

void finish_latency(const DisplayInfo& info, const DramInfo& dram, WmLatency* table) {
  WmLatency& t = *table;
  t.levels = wm_levels(info);
  for (uint8_t i = t.levels; i < 8; ++i) t.us[i] = 0;
  if (info.platform == Platform::Dg2)
    for (uint8_t i = 0; i < t.levels; ++i) t.us[i] = uint16_t(t.us[i] * 2u);
  if (info.version == 35) t.us[0] = 0;
  // A level above 0 that reads 0 is unusable, and so is every level above it.
  for (uint8_t i = 1; i < t.levels; ++i) {
    if (t.us[i] != 0) continue;
    for (uint8_t j = i; j < t.levels; ++j) t.us[j] = 0;
    break;
  }
  // Monotonic: a usable level is never below the one under it.
  for (uint8_t i = 1; i < t.levels; ++i) t.us[i] = (t.us[i] != 0 && t.us[i] < t.us[i - 1]) ? t.us[i - 1] : t.us[i];
  auto add_to_used = [&](uint16_t extra) {
    t.us[0] = uint16_t(t.us[0] + extra);
    for (uint8_t i = 1; i < t.levels; ++i) t.us[i] = t.us[i] ? uint16_t(t.us[i] + extra) : 0;
  };
  if (t.us[0] == 0) add_to_used(wm_read_latency_us(info));
  if ((skylake_class(info) || info.version == 11) && dram.has_16gb_dimms) add_to_used(1);
}

MemoryStatus IntelDisplaySklMemory::pcode_read(uint32_t mbox, uint32_t* data0, uint32_t* data1) {
  last_pcode_ = pcode_.read(mbox, data0, data1);
  if (last_pcode_ == PcodeStatus::DeviceNotAnswering) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
  if (last_pcode_ != PcodeStatus::Ok) [[unlikely]] return MemoryStatus::PcodeFailed;
  return MemoryStatus::Ok;
}

MemoryStatus IntelDisplaySklMemory::read_dimm_registers(ChannelInfo* ch0, ChannelInfo* ch1) {
  const uint32_t v0 = r_.read32(kMadDimmCh0), v1 = r_.read32(kMadDimmCh1);
  if (v0 == 0xFFFFFFFFu || v1 == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
  *ch0 = decode_mad_dimm(info_.version, v0);
  *ch1 = decode_mad_dimm(info_.version, v1);
  return MemoryStatus::Ok;
}

MemoryStatus IntelDisplaySklMemory::read_dram(DramInfo* out) {
  DramInfo d;
  if (info_.platform == Platform::Dg2) {
    *out = d;   // DG2 reads no DRAM information (12.9.4)
    return MemoryStatus::Ok;
  }
  if (broxton_class(info_)) {
    DramType type = DramType::Unknown;
    for (uint32_t n = 8; n <= 11; ++n) {
      const DunitInfo unit = decode_bxt_dunit(r_.read32(bxt_dunit(n)));
      if (!unit.present) continue;
      ++d.channels;
      if (type == DramType::Unknown) type = unit.type;
      else if (unit.type != type) [[unlikely]] return MemoryStatus::Undecodable;   // mixed types are not a configuration
    }
    if (d.channels == 0 || type == DramType::Unknown) [[unlikely]] return MemoryStatus::Undecodable;
    d.type = type;
    d.valid = true;
    *out = d;
    return MemoryStatus::Ok;
  }

  // Versions 9 and 11 read the DIMM registers (16 Gb rule, symmetric population).
  if (info_.version <= 11) {
    ChannelInfo ch0, ch1;
    const MemoryStatus status = read_dimm_registers(&ch0, &ch1);
    if (status != MemoryStatus::Ok) [[unlikely]] return status;
    const uint8_t populated = uint8_t(ch0.populated() + ch1.populated());
    // Undecodable DIMM registers (nothing populated, no width) count as "16 Gb DIMMs present" (12.9.4).
    const bool undecodable = populated == 0 || (ch0.populated() && ch0.l.present() && ch0.l.width == 0) ||
                             (ch1.populated() && ch1.l.present() && ch1.l.width == 0);
    d.has_16gb_dimms = undecodable || ch0.is_16gb || ch1.is_16gb;
    d.symmetric = populated == 2 && ch0 == ch1 && (!ch0.s.present() || ch0.s == ch0.l);
    if (info_.version < 11) {
      const uint32_t inter = r_.read32(kMadInterChannel);
      if (inter == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
      d.type = decode_mad_inter_channel(inter);
      d.channels = populated;
      d.valid = populated != 0;
      *out = d;
      return MemoryStatus::Ok;
    }
  }

  if (info_.version <= 13) {
    uint32_t data0 = 0;
    const MemoryStatus status = pcode_read(pcode::kMemSubsystemInfo | pcode::kMemSsReadGlobalInfo, &data0, nullptr);
    if (status != MemoryStatus::Ok) [[unlikely]] return status;
    d.type = decode_pcode_dram_type(info_.version, bits(data0, 3, 0));
    d.channels = uint8_t(bits(data0, 7, 4));
    d.qgv_points = uint8_t(bits(data0, 11, 8));
    d.psf_points = uint8_t(bits(data0, 13, 12));
    if (d.type == DramType::Unknown) [[unlikely]] return MemoryStatus::Undecodable;
    d.valid = true;
    *out = d;
    return MemoryStatus::Ok;
  }

  const uint32_t global = r_.read32(reg::kMtlMemSsInfoGlobal);
  if (global == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
  d.type = decode_mtl_dram_type(reg::kMtlDdrTypeMask.take(global));
  d.channels = uint8_t(reg::kMtlNOfPopulatedChMask.take(global));
  if (info_.version >= 35 && d.channels == 15) d.channels = 16;   // Wa_16030862157
  d.qgv_points = uint8_t(reg::kMtlNOfEnabledQgvPointsMask.take(global));
  d.ecc_impacts_bandwidth = info_.version >= 35 && reg::kXe3pEccImpactingDe.take(global) != 0;
  if (d.type == DramType::Unknown) [[unlikely]] return MemoryStatus::Undecodable;
  d.valid = true;
  *out = d;
  return MemoryStatus::Ok;
}

MemoryStatus IntelDisplaySklMemory::read_qgv_points(uint8_t count, QgvPoint (&points)[kMaxQgvPoints]) {
  if (info_.version < 11 || info_.platform == Platform::Dg2) [[unlikely]] return MemoryStatus::NotSupported;
  if (info_.platform == Platform::Dg1) {
    const uint32_t perf = r_.read32(kDg1SaPerfStatus), bios = r_.read32(kDg1McBiosData);
    const uint32_t low = r_.read32(kDg1TcPreLow), high = r_.read32(kDg1TcPreHigh);
    if ((perf & bios & low & high) == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
    points[0] = decode_dg1_qgv_point(perf, bios, low, high);
    if (points[0].dclk_mhz == 0) [[unlikely]] return MemoryStatus::Undecodable;
    return MemoryStatus::Ok;
  }
  const uint32_t limit = info_.version >= 14 ? kMaxQgvPoints : kMaxPcodeQgvPoints;
  if (count > limit) [[unlikely]] return MemoryStatus::OutOfRange;
  for (uint32_t i = 0; i < count; ++i) {
    if (info_.version >= 14) {
      const uint32_t low = r_.read32(reg::MtlMemSsInfoQgvPointLow(i)), high = r_.read32(reg::MtlMemSsInfoQgvPointHigh(i));
      if (low == 0xFFFFFFFFu && high == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
      points[i] = decode_mtl_qgv_point(low, high);
    } else {
      uint32_t data0 = 0, data1 = 0;
      const MemoryStatus status = pcode_read(pcode::kMemSubsystemInfo | pcode::mem_ss_read_qgv_point(i), &data0, &data1);
      if (status != MemoryStatus::Ok) [[unlikely]] return status;
      points[i] = decode_pcode_qgv_point(data0, data1);
    }
    if (points[i].dclk_mhz == 0) [[unlikely]] return MemoryStatus::Undecodable;
  }
  return MemoryStatus::Ok;
}

MemoryStatus IntelDisplaySklMemory::read_psf_points(uint8_t count, uint8_t (&clocks)[kMaxPsfPoints]) {
  if (info_.version < 12 || info_.version > 13) [[unlikely]] return MemoryStatus::NotSupported;
  if (count > kMaxPsfPoints) [[unlikely]] return MemoryStatus::OutOfRange;
  if (count == 0) return MemoryStatus::Ok;
  uint32_t data0 = 0;
  const MemoryStatus status = pcode_read(pcode::kMemSubsystemInfo | pcode::kMemSsReadPsfGvInfo, &data0, nullptr);
  if (status != MemoryStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < count; ++i) clocks[i] = uint8_t(data0 >> (8u * i));
  return MemoryStatus::Ok;
}

MemoryStatus IntelDisplaySklMemory::read_latency(WmLatency* out) {
  WmLatency t;
  t.levels = wm_levels(info_);
  if (info_.version >= 14) {
    constexpr uint32_t kRegs[3] = {reg::kMtlLatencyLp0Lp1, reg::kMtlLatencyLp2Lp3, reg::kMtlLatencyLp4Lp5};
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t v = r_.read32(kRegs[i]);
      if (v == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
      t.us[2 * i] = uint16_t(reg::kMtlLatencyLevelEvenMask.take(v));
      t.us[2 * i + 1] = uint16_t(reg::kMtlLatencyLevelOddMask.take(v));
    }
  } else {
    for (uint32_t half = 0; half < 2; ++half) {
      uint32_t data0 = half;
      const MemoryStatus status = pcode_read(pcode::kReadMemLatency, &data0, nullptr);
      if (status != MemoryStatus::Ok) [[unlikely]] return status;
      for (uint32_t b = 0; b < 4; ++b) t.us[4 * half + b] = uint16_t((data0 >> (8u * b)) & 0xFFu);
    }
  }
  *out = t;
  return MemoryStatus::Ok;
}

MemoryStatus IntelDisplaySklMemory::read_sagv_block_time(uint16_t* out_us) {
  if (broxton_class(info_)) {
    *out_us = 0;   // no SAGV on Broxton / Gemini Lake
    return MemoryStatus::Ok;
  }
  if (info_.version <= 10) {
    *out_us = 30;
    return MemoryStatus::Ok;
  }
  if (info_.version == 11) {
    *out_us = 10;
    return MemoryStatus::Ok;
  }
  if (info_.version <= 13) {
    uint32_t data0 = 0;
    const MemoryStatus status = pcode_read(pcode::kReadSagvBlockTimeUs, &data0, nullptr);
    if (status != MemoryStatus::Ok) [[unlikely]] return status;
    *out_us = uint16_t(data0 > 0xFFFFu ? 0xFFFFu : data0);
    return MemoryStatus::Ok;
  }
  const uint32_t v = r_.read32(reg::kMtlLatencySagv);
  if (v == 0xFFFFFFFFu) [[unlikely]] return MemoryStatus::DeviceNotAnswering;
  *out_us = uint16_t(reg::kMtlLatencyQclkSagv.take(v));
  return MemoryStatus::Ok;
}

}  // namespace hardware::intel_display_skl
