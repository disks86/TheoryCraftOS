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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBandwidth.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1u) / b; }
constexpr int32_t max_i(int32_t a, int32_t b) { return a > b ? a : b; }
constexpr uint32_t min_u(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint8_t clamp_planes(int32_t value) { return value <= 0 ? 0 : value >= 0xFF ? 0xFE : uint8_t(value); }

bool lpddr(DramType type) { return type == DramType::Lpddr4 || type == DramType::Lpddr5; }

}  // namespace

const char* bandwidth_status_name(BandwidthStatus status) {
  switch (status) {
    case BandwidthStatus::Ok: return "ok";
    case BandwidthStatus::NotSupported: return "not supported on this platform";
    case BandwidthStatus::Unlimited: return "no bandwidth information: not limited";
    case BandwidthStatus::NoPoint: return "no QGV point provides the bandwidth";
    case BandwidthStatus::PcodeFailed: return "pcode failed";
    case BandwidthStatus::Rejected: return "pcode rejected the QGV restriction";
    case BandwidthStatus::TimedOut: return "pcode did not confirm the QGV restriction";
  }
  return "?";
}

bool bw_soc_params(const DisplayInfo& info, DramType type, BwSocParams* out) {
  BwSocParams p;
  switch (info.platform) {
    case Platform::IceLake: case Platform::JasperLake: case Platform::ElkhartLake: p = {25, 10, 8, 128}; break;
    case Platform::RocketLake: p = {20, 10, 8, 128}; break;
    case Platform::TigerLake: case Platform::Dg1: p = {34, 10, 16, 256}; break;
    case Platform::AlderLakeS: p = {38, 10, 16, 256}; break;
    case Platform::AlderLakeP: p = {38, 20, 16, 256}; break;
    case Platform::MeteorLake: case Platform::LunarLake: p = {38, 10, 32, 256}; break;
    case Platform::Battlemage: p = {53, uint8_t(type == DramType::GddrEcc ? 45 : 30), 32, 256}; break;
    case Platform::PantherLake: p = {uint16_t(info.subplatform == Subplatform::WildcatLake ? 22 : 65), 10, 32, 256}; break;
    case Platform::NovaLake: p = {65, 10, 32, 256}; break;
    default: return false;
  }
  *out = p;
  return true;
}

bool bw_mem_params(const DisplayInfo& info, DramType type, BwMemParams* out) {
  BwMemParams p;
  if (info.version == 11) {
    // Version 11 uses the burst length only (its caps and de-interleave come from the channel count, 12.9.4).
    switch (type) {
      case DramType::Ddr4: p = {4, 1, 64, 1}; break;
      case DramType::Ddr5: case DramType::Lpddr4: case DramType::Lpddr5: p = {8, 0, 64, 1}; break;
      default: return false;
    }
  } else if (info.version <= 13) {
    // Versions 12/13 (DG2 has its fixed point): every one of them still scans out Y-tiled surfaces, so the parenthesised values apply.
    if (info.platform == Platform::RocketLake && type == DramType::Lpddr4) p = {8, 4, 32, 2};
    else switch (type) {
      case DramType::Ddr4: p = {8, 2, 64, 1}; break;
      case DramType::Ddr5: p = {16, 4, 32, 1}; break;
      case DramType::Lpddr4: case DramType::Lpddr5: p = {16, 8, 16, 2}; break;
      default: return false;
    }
  } else {
    switch (type) {
      case DramType::Ddr4: p = {4, 2, 64, 2}; break;
      case DramType::Ddr5: p = {8, 4, 32, 2}; break;
      case DramType::Lpddr4: case DramType::Lpddr5: p = {16, uint8_t(info.version >= 35 ? 16 : 8), 16, 4}; break;   // Wa_16030862157
      case DramType::Gddr: case DramType::GddrEcc: p = {0, 0, 32, 1}; break;
      default: return false;
    }
  }
  *out = p;
  return true;
}

BandwidthStatus build_bw_table(const DisplayInfo& info, const DramInfo& dram, ArrayView<const QgvPoint> points,
                               ArrayView<const uint8_t> psf_clocks, BwTable* out) {
  BwTable t;
  if (info.version < 11) [[unlikely]] return BandwidthStatus::NotSupported;
  if (info.platform == Platform::Dg2) {
    // One point, independent of the plane count.
    const uint32_t bw = info.subplatform == Subplatform::Dg2G11 ? 38000u : 50000u;
    for (uint32_t g = 0; g < kBwGroups; ++g) t.num_planes[g] = kBwNoPlaneLimit, t.derated[g][0] = bw;
    t.peak[0] = bw;
    t.points = t.real_points = 1;
    t.limited = true;
    *out = t;
    return BandwidthStatus::Ok;
  }
  *out = t;
  BwSocParams soc;
  BwMemParams mem;
  if (!dram.valid || points.empty() || points.size() > kMaxQgvPoints || psf_clocks.size() > kMaxPsfPoints ||
      !bw_soc_params(info, dram.type, &soc) || !bw_mem_params(info, dram.type, &mem)) [[unlikely]]
    return BandwidthStatus::Unlimited;

  uint32_t dclk_max = 0;
  for (const QgvPoint& p : points) {
    if (p.dclk_mhz == 0) [[unlikely]] return BandwidthStatus::Unlimited;
    dclk_max = p.dclk_mhz > dclk_max ? p.dclk_mhz : dclk_max;
  }
  t.points = t.real_points = uint8_t(points.size());
  int32_t channels = dram.channels ? dram.channels : 1;

  if (info.platform == Platform::Battlemage) {
    const uint32_t peak_max = uint32_t(channels) * (mem.channel_width / 8u) * dclk_max;
    const uint32_t maxdebw = min_u(soc.deprogbwlimit_gbs * 1000u, peak_max * 60u / 100u);
    for (uint32_t i = 0; i < points.size(); ++i) {
      const uint32_t peak = uint32_t(channels) * (mem.channel_width / 8u) * points[i].dclk_mhz;
      t.peak[i] = peak;
      const uint32_t bw = min_u(maxdebw, (100u - soc.derating) * peak / 100u);
      for (uint32_t g = 0; g < kBwGroups; ++g) t.derated[g][i] = bw;
    }
    for (uint32_t g = 0; g < kBwGroups; ++g) t.num_planes[g] = kBwNoPlaneLimit;
  } else if (info.version == 11) {
    const uint32_t maxdebw = min_u(soc.deprogbwlimit_gbs * 1000u, dclk_max * 16u * 6u / 10u);
    const int32_t ipqdepth = int32_t(soc.displayrtids) / channels < 16 ? int32_t(soc.displayrtids) / channels : 16;
    const int32_t deinterleave = int32_t(ceil_div(uint32_t(channels), 4));   // version 11 scans out Y-tiled surfaces
    for (uint32_t g = 0; g < kBwGroups; ++g) {
      const int32_t clpchgroup = (int32_t(soc.deburst) * deinterleave / channels) << g;
      t.num_planes[g] = clpchgroup > 0 ? clamp_planes((ipqdepth - clpchgroup) / clpchgroup + 1) : 0;
      for (uint32_t i = 0; i < points.size(); ++i) {
        const QgvPoint& p = points[i];
        const int32_t ct = max_i(p.t_rc, int32_t(p.t_rp) + p.t_rcd + (clpchgroup - 1) * mem.t_bl + p.t_rdpre);
        const uint64_t bw = ct > 0 ? uint64_t(p.dclk_mhz) * uint32_t(clpchgroup) * 32u * uint32_t(channels) / uint32_t(ct) : 0;
        const uint64_t derated = bw * (100u - soc.derating) / 100u;
        t.derated[g][i] = derated < maxdebw ? uint32_t(derated) : maxdebw;
      }
    }
  } else {
    int32_t deinterleave = mem.deinterleave;
    if (lpddr(dram.type) && info.version < 14) channels *= 2;
    if (mem.max_channels && channels < mem.max_channels) deinterleave = deinterleave / 2 > 1 ? deinterleave / 2 : 1;
    if (mem.max_channels && channels > mem.max_channels) channels = mem.max_channels;
    const uint32_t peakbw = uint32_t(channels) * (mem.channel_width / 8u) * dclk_max;
    const uint32_t maxdebw = min_u(soc.deprogbwlimit_gbs * 1000u, peakbw * 60u / 100u);
    const int32_t ipqdepth = soc.displayrtids / channels < 16 ? int32_t(soc.displayrtids) / channels : 16;
    const int32_t clperchgroup = 4 * (8 / channels > 1 ? 8 / channels : 1) * deinterleave;
    t.num_planes[0] = kBwNoPlaneLimit;
    for (uint32_t g = 0; g < kBwGroups; ++g) {
      const int32_t clpchgroup = (int32_t(soc.deburst) * deinterleave / channels) << g;
      if (g + 1 < kBwGroups)
        t.num_planes[g + 1] = (clpchgroup > 0 && clpchgroup < clperchgroup) ? clamp_planes((ipqdepth - clpchgroup) / clpchgroup) : 0;
      for (uint32_t i = 0; i < points.size(); ++i) {
        const QgvPoint& p = points[i];
        const int32_t ct = max_i(p.t_rc, int32_t(p.t_rp) + p.t_rcd + (clpchgroup - 1) * mem.t_bl + p.t_rdpre);
        const uint64_t bw = ct > 0 ? uint64_t(p.dclk_mhz) * uint32_t(clpchgroup) * 32u * uint32_t(channels) / uint32_t(ct) : 0;
        const uint64_t derated = bw * (100u - soc.derating) / 100u;
        t.derated[g][i] = derated < maxdebw ? uint32_t(derated) : maxdebw;
      }
    }
    for (uint32_t i = 0; i < points.size(); ++i) t.peak[i] = uint32_t(channels) * (mem.channel_width / 8u) * points[i].dclk_mhz;
  }

  // Version 30+: a synthetic point at the peak threshold when there are 2 to 7 real points.
  if (info.version >= 30 && t.points >= 2 && t.points <= 7) {
    t.peak[t.points] = kBwPeakThresholdMbs;
    for (uint32_t g = 0; g < kBwGroups; ++g) t.derated[g][t.points] = kBwPeakThresholdMbs;
    ++t.points;
  }
  t.psf_points = uint8_t(psf_clocks.size());
  for (uint32_t i = 0; i < psf_clocks.size(); ++i) t.psf_bw[i] = psf_bandwidth_mbs(psf_clocks[i]);
  t.limited = true;
  *out = t;
  return BandwidthStatus::Ok;
}

uint32_t bw_available(const DisplayInfo& info, const BwTable& table, uint32_t planes, uint32_t point) {
  if (point >= table.points || point >= kMaxQgvPoints) return 0;
  if (info.version >= 12) {
    for (uint32_t g = kBwGroups; g-- > 0;)
      if (planes <= table.num_planes[g]) return table.derated[g][point];
    return 0;
  }
  const uint32_t n = planes ? planes : 1;
  for (uint32_t g = 0; g < kBwGroups; ++g)
    if (n >= table.num_planes[g]) return table.derated[g][point];
  return 0;
}

uint32_t bw_required_mbs(const DisplayInfo& info, ArrayView<const PlaneDataRate> planes, bool iommu) {
  uint64_t total = 0;
  for (const PlaneDataRate& p : planes) total += uint64_t(p.pixel_rate_khz) * p.cpp;
  uint64_t mbs = ceil_div(total, 1000);
  if (iommu && info.version >= 13) mbs = ceil_div(mbs * 105u, 100u);
  return mbs > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(mbs);
}

BandwidthStatus choose_points(const DisplayInfo& info, const BwTable& table, uint32_t required, uint32_t planes, bool sagv_ok,
                              QgvChoice* out) {
  QgvChoice c;
  if (info.version < 11) [[unlikely]] return BandwidthStatus::NotSupported;
  if (info.version >= 14) {
    // Without information the bandwidth cannot be named: block SAGV (the punit then keeps the highest point).
    if (!sagv_ok || !table.limited) {
      c.pm_demand_bw = 0xFFFF;
      *out = c;
      return BandwidthStatus::Ok;
    }
    uint32_t best = 0xFFFFFFFFu, peak = 0;
    for (uint32_t i = 0; i < table.points; ++i) {
      const uint32_t bw = bw_available(info, table, planes, i);
      if (bw < required || bw >= best) continue;
      best = bw;
      peak = table.peak[i];
    }
    if (peak == 0) [[unlikely]] return BandwidthStatus::NoPoint;
    c.pm_demand_bw = uint16_t(peak / 100u > 0xFFFFu ? 0xFFFFu : peak / 100u);
    *out = c;
    return BandwidthStatus::Ok;
  }
  const uint16_t all_qgv = uint16_t((1u << table.points) - 1u);
  const uint8_t all_psf = uint8_t((1u << table.psf_points) - 1u);
  if (!table.limited) {
    c.qgv_allowed = all_qgv;
    c.psf_allowed = all_psf;
    *out = c;
    return BandwidthStatus::Ok;
  }
  uint32_t best_bw = 0;
  uint16_t best = 0;
  for (uint32_t i = 0; i < table.points; ++i) {
    const uint32_t bw = bw_available(info, table, planes, i);
    c.qgv_allowed = uint16_t(c.qgv_allowed | (bw >= required ? 1u << i : 0u));
    if (bw > best_bw) best_bw = bw, best = uint16_t(1u << i);
  }
  for (uint32_t i = 0; i < table.psf_points; ++i) c.psf_allowed = uint8_t(c.psf_allowed | (table.psf_bw[i] >= required ? 1u << i : 0u));
  if (c.qgv_allowed == 0) [[unlikely]] return BandwidthStatus::NoPoint;
  if (table.psf_points && c.psf_allowed == 0) [[unlikely]] return BandwidthStatus::NoPoint;
  // SAGV cannot be tolerated: only the single point with the highest bandwidth stays allowed.
  if (!sagv_ok) c.qgv_allowed = best;
  *out = c;
  return BandwidthStatus::Ok;
}

uint32_t qgv_restriction(const BwTable& table, const QgvChoice& choice) {
  const uint32_t all_qgv = (1u << table.points) - 1u, all_psf = (1u << table.psf_points) - 1u;
  return ((~uint32_t(choice.qgv_allowed) & all_qgv) & 0xFFu) | (((~uint32_t(choice.psf_allowed) & all_psf) & 7u) << 8);
}

uint32_t qgv_restriction_sagv_off(const DisplayInfo& info, const BwTable& table) {
  QgvChoice c;
  uint32_t best = 0;
  for (uint32_t i = 0; i < table.points; ++i) {
    const uint32_t bw = bw_available(info, table, 0, i);
    if (bw > best) best = bw, c.qgv_allowed = uint16_t(1u << i);
  }
  uint32_t best_psf = 0;
  for (uint32_t i = 0; i < table.psf_points; ++i) {
    if (table.psf_bw[i] > best_psf) best_psf = table.psf_bw[i], c.psf_allowed = uint8_t(1u << i);
    else if (table.psf_bw[i] == best_psf) c.psf_allowed = uint8_t(c.psf_allowed | (1u << i));
  }
  return qgv_restriction(table, c);
}

// ------------------------------------------------------------------ SAGV control

bool IntelDisplaySklSagv::has_sagv() const {
  return info_.platform != Platform::Broxton && info_.platform != Platform::GeminiLake;
}

BandwidthStatus IntelDisplaySklSagv::finish_9(PcodeStatus status, State on_success) {
  last_pcode_ = status;
  if (status == PcodeStatus::Ok) {
    state_ = on_success;
    return BandwidthStatus::Ok;
  }
  // Skylake firmware that does not control SAGV answers "illegal command": stop trying (12.9.4).
  if (status == PcodeStatus::IllegalCommand && info_.platform == Platform::Skylake) {
    state_ = State::NotControlled;
    return BandwidthStatus::Ok;
  }
  return BandwidthStatus::PcodeFailed;
}

BandwidthStatus IntelDisplaySklSagv::enable() {
  if (info_.version > 10 || !has_sagv()) [[unlikely]] return BandwidthStatus::NotSupported;
  if (state_ == State::Enabled || state_ == State::NotControlled) return BandwidthStatus::Ok;
  return finish_9(pcode_.write(pcode::kSagvControl, pcode::kSagvEnable), State::Enabled);
}

BandwidthStatus IntelDisplaySklSagv::disable() {
  if (info_.version > 10 || !has_sagv()) [[unlikely]] return BandwidthStatus::NotSupported;
  if (state_ == State::Disabled || state_ == State::NotControlled) return BandwidthStatus::Ok;
  // Repeat the disable request until the reply says "disabled", for 1 ms (the request-until-acknowledged form of 6.2).
  return finish_9(pcode_.request(pcode::kSagvControl, pcode::kSagvDisable, pcode::kSagvIsDisabled, pcode::kSagvIsDisabled, 1),
                  State::Disabled);
}

BandwidthStatus IntelDisplaySklSagv::restrict_points(uint32_t restriction) {
  if (info_.version < 11 || info_.version > 13) [[unlikely]] return BandwidthStatus::NotSupported;
  const uint64_t start = time_.now_us();
  for (;;) {
    uint32_t reply = restriction & 0x7FFu;
    last_pcode_ = pcode_.read(pcode::kSagvDeMemSsConfig, &reply, nullptr);
    if (last_pcode_ != PcodeStatus::Ok) [[unlikely]] return BandwidthStatus::PcodeFailed;
    const uint32_t qgv = reply & 3u, psf = (reply >> 2) & 3u;
    if (qgv == 2 || psf == 2) [[unlikely]] return BandwidthStatus::Rejected;
    if (qgv == 0 && psf == 0) {
      restriction_ = restriction & 0x7FFu;
      return BandwidthStatus::Ok;
    }
    if (time_.now_us() - start >= kRestrictTimeoutUs) [[unlikely]] return BandwidthStatus::TimedOut;
    time_.delay_us(kRestrictPollUs);
  }
}

BandwidthStatus IntelDisplaySklSagv::pre_update(uint32_t new_restriction) {
  const uint32_t both = restriction_ | (new_restriction & 0x7FFu);
  if (both == restriction_) return BandwidthStatus::Ok;
  return restrict_points(both);
}

BandwidthStatus IntelDisplaySklSagv::post_update(uint32_t new_restriction) {
  new_restriction &= 0x7FFu;
  if (new_restriction == restriction_) return BandwidthStatus::Ok;
  return restrict_points(new_restriction);
}

}  // namespace hardware::intel_display_skl
