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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyWatermarks.hpp"

namespace hardware::intel_display_legacy {

namespace {

// INSTPM (0x20C0, docs/Hardware/Intel/DisplaySkylakeAndLater.Registers.md) and DISP_ARB_CTL (0x45000, section 12.19) are not in the
// generated register table.
constexpr reg::Reg kInstpm{0x20C0, reg::Base::Absolute, 0x0, 0, 0, {}};
constexpr reg::Reg kDispArbCtl{0x45000, reg::Base::Absolute, 0x0, 0, 0, {}};
constexpr uint32_t kInstpmSelfEnable = 1u << 12;
constexpr uint32_t kDispFbcWmDisable = 1u << 15;
constexpr uint32_t kDispDataPartition56 = 1u << 6;   // DISP_ARB_CTL2
constexpr uint32_t kWmMiscDataPartition56 = 1u << 0; // WM_MISC (Haswell, Broadwell)
constexpr uint32_t kFwBlcSelfFifoMask = 1u << 16;
constexpr uint32_t kPineviewSelfRefreshEnable = 1u << 30;
constexpr uint32_t kLpEnable = 1u << 31;

// Latencies of section 12.19 in 0.1 us.
constexpr uint32_t kGmchPlaneLatency = 50;     // 5 us
constexpr uint32_t kGmchSelfRefreshLatency = 60;  // 6 us
constexpr uint32_t kI965SelfRefreshLatency = 120; // 12 us
constexpr uint32_t kG4xLatency[3] = {50, 120, 350};

constexpr uint64_t div_up(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }

uint64_t method1_ns(uint32_t clock_khz, uint32_t cpp, uint32_t latency_ns) {
  return div_up(uint64_t{clock_khz} * cpp * latency_ns, 1000000);
}

uint64_t method2_ns(uint32_t clock_khz, uint32_t htotal, uint32_t width, uint32_t cpp, uint32_t latency_ns) {
  if (htotal == 0) [[unlikely]] return 0;
  const uint64_t lines = uint64_t{latency_ns} * clock_khz / (uint64_t{htotal} * 1000000);
  return (lines + 1) * width * cpp;
}

uint32_t gmch_wm_ns(uint32_t clock_khz, const wm::FifoParameters& p, uint32_t fifo_size, uint32_t cpp, uint32_t latency_ns) {
  const int64_t entries = static_cast<int64_t>(div_up(method1_ns(clock_khz, cpp, latency_ns), p.cacheline)) + p.guard;
  int64_t value = static_cast<int64_t>(fifo_size) - entries;
  value = value > p.max_wm ? p.max_wm : value;
  value = value <= 0 ? p.default_wm : value;
  return static_cast<uint32_t>(value < 8 ? 8 : value);
}

// The watermark of a plane that does not fetch: its FIFO less the guard, within the maximum.
uint32_t idle_wm(const wm::FifoParameters& p, uint32_t fifo_size) {
  const uint32_t value = fifo_size > p.guard ? fifo_size - p.guard : 0;
  return value > p.max_wm ? p.max_wm : value;
}

bool primary_active(const WmPipe& pipe) { return pipe.active && pipe.primary.enabled && pipe.pixel_rate_khz != 0; }

uint32_t count_active(ArrayView<const WmPipe> pipes, size_t* last) {
  uint32_t count = 0;
  for (size_t i = 0; i < pipes.size(); ++i) {
    if (pipes[i].active) {
      ++count;
      *last = i;
    }
  }
  return count;
}

const wm::FifoParameters& i9xx_parameters(Platform platform, uint8_t plane) {
  switch (platform) {
    case Platform::I830:
    case Platform::I85x: return plane == 0 ? wm::kI830PlaneA : wm::kI830PlanesBC;
    case Platform::I915G:
    case Platform::I915GM: return wm::kI915;
    default: return wm::kI945;
  }
}

bool is_i9xx_wm(Platform p) {
  return p == Platform::I830 || p == Platform::I85x || p == Platform::I915G || p == Platform::I915GM || p == Platform::I945G ||
         p == Platform::I945GM || p == Platform::G33;
}

}  // namespace

// --- Methods and the Gen2/Gen3 formula

uint64_t wm::method1(uint32_t clock_khz, uint32_t cpp, uint32_t latency_01us) { return method1_ns(clock_khz, cpp, latency_01us * 100u); }

uint64_t wm::method2(uint32_t clock_khz, uint32_t htotal, uint32_t width, uint32_t cpp, uint32_t latency_01us) {
  return method2_ns(clock_khz, htotal, width, cpp, latency_01us * 100u);
}

uint32_t wm::gmch_plane_wm(uint32_t clock_khz, const FifoParameters& parameters, uint32_t fifo_size, uint32_t cpp, uint32_t latency_01us) {
  return gmch_wm_ns(clock_khz, parameters, fifo_size, cpp, latency_01us * 100u);
}

uint32_t wm::gmch_fifo_size(Platform platform, uint32_t dsparb, uint8_t plane) {
  if (platform == Platform::I845G || platform == Platform::I865G) return plane == 0 ? dsparb & 0x7F : 0;
  const bool gen2 = platform == Platform::I830 || platform == Platform::I85x;
  const uint32_t bits = gen2 ? 9 : 7;
  const uint32_t mask = (1u << bits) - 1;
  const uint32_t a = dsparb & mask;
  if (plane == 0) return a;
  const uint32_t b_end = (dsparb >> bits) & mask;
  return b_end > a ? b_end - a : 0;
}

Optional<tables::PineviewLatency> pineview_latency(bool desktop, bool ddr3, uint32_t fsb_mhz, uint32_t memory_mhz) {
  for (const tables::PineviewLatency& row : tables::kPineviewLatencies) {
    if (row.desktop == desktop && row.ddr3 == ddr3 && row.fsb_mhz == fsb_mhz && row.memory_mhz == memory_mhz) return row;
  }
  return {};
}

// --- Gen2, Gen3, Pineview, i965

Optional<WmPlan> compute_gmch_watermarks(Platform platform, ArrayView<const WmPipe> pipes, uint32_t dsparb,
                                         const tables::PineviewLatency* pineview) {
  if (pipes.size() > 2) [[unlikely]] return {};
  size_t last = 0;
  const bool single = count_active(pipes, &last) == 1;
  const WmPipe none{};
  const WmPipe& a = pipes.size() > 0 ? pipes[0] : none;
  const WmPipe& b = pipes.size() > 1 ? pipes[1] : none;
  WmPlan plan;

  if (platform == Platform::Pineview) {
    // Self-refresh only; with no matching latency row CxSR stays off (section 12.19).
    if (!single || pineview == nullptr || !primary_active(pipes[last])) return plan;
    const WmPipe& p = pipes[last];
    const uint32_t display = gmch_wm_ns(p.pixel_rate_khz, wm::kPineviewDisplay, wm::kPineviewDisplay.fifo_size, p.primary.cpp, pineview->display_sr);
    const uint32_t cursor = gmch_wm_ns(p.pixel_rate_khz, wm::kPineviewCursor, wm::kPineviewCursor.fifo_size, 4, pineview->cursor_sr);
    const uint32_t display_hpll =
        gmch_wm_ns(p.pixel_rate_khz, wm::kPineviewDisplayHpllOff, wm::kPineviewDisplayHpllOff.fifo_size, p.primary.cpp, pineview->display_hpll_off);
    const uint32_t cursor_hpll = gmch_wm_ns(p.pixel_rate_khz, wm::kPineviewCursor, wm::kPineviewCursor.fifo_size, 4, pineview->cursor_hpll_off);
    plan.add(reg::kDspfw1, (display & 0x1FFu) << 23, 0x1FFu << 23);
    plan.add(reg::kDspfw3, ((cursor & 0x3Fu) << 24) | ((cursor_hpll & 0x3Fu) << 16) | (display_hpll & 0x1FFu),
             (0x3Fu << 24) | (0x3Fu << 16) | 0x1FFu);
    plan.cxsr = true;
    return plan;
  }

  if (platform == Platform::I845G || platform == Platform::I865G) {
    const uint32_t fifo = wm::gmch_fifo_size(platform, dsparb, 0);
    const uint32_t value = primary_active(a) ? gmch_wm_ns(a.pixel_rate_khz, wm::kI845, fifo, a.primary.cpp, kGmchPlaneLatency * 100)
                                             : idle_wm(wm::kI845, fifo);
    plan.add(reg::kFwBlc, (3u << 8) | (value & 0xFFu), 0xFFFu);
    return plan;
  }

  if (is_i9xx_wm(platform)) {
    uint32_t values[2];
    for (uint8_t plane = 0; plane < 2; ++plane) {
      const WmPipe& p = plane == 0 ? a : b;
      const wm::FifoParameters& params = i9xx_parameters(platform, plane);
      const uint32_t fifo = wm::gmch_fifo_size(platform, dsparb, plane);
      values[plane] = primary_active(p) ? gmch_wm_ns(p.pixel_rate_khz, params, fifo, p.primary.cpp, kGmchPlaneLatency * 100) : idle_wm(params, fifo);
    }
    plan.add(reg::kFwBlc, ((values[1] & 0x3Fu) << 16) | (values[0] & 0x3Fu) | (1u << 24) | (1u << 8));
    plan.add(reg::kFwBlc2, 2u | (1u << 8));
    const bool sr_platform = platform == Platform::I945G || platform == Platform::I945GM || platform == Platform::I915GM;
    if (sr_platform && single && primary_active(pipes[last])) {
      const WmPipe& p = pipes[last];
      const wm::FifoParameters& params = i9xx_parameters(platform, 0);
      const uint32_t cpp = platform == Platform::I945G ? p.primary.cpp : 4u;
      const int64_t entries = static_cast<int64_t>(
          div_up(method2_ns(p.pixel_rate_khz, p.htotal, p.primary.width, cpp, kGmchSelfRefreshLatency * 100), params.cacheline));
      int64_t srwm = static_cast<int64_t>(params.fifo_size) - entries;
      srwm = srwm < 1 ? 1 : srwm;
      if (platform == Platform::I915GM) {
        plan.add(reg::kFwBlcSelf, static_cast<uint32_t>(srwm) & 0x3Fu);
        plan.cxsr = p.primary_tiled;
      } else {
        plan.add(reg::kFwBlcSelf, kFwBlcSelfFifoMask | (static_cast<uint32_t>(srwm) & 0xFFu));
        plan.cxsr = true;
      }
    }
    return plan;
  }

  if (platform == Platform::I965G || platform == Platform::I965GM) {
    // Settled from the reference driver: with more than one pipe the self-refresh values are 1 and 16.
    uint32_t srwm = 1, cursor_sr = 16;
    if (single && primary_active(pipes[last])) {
      const WmPipe& p = pipes[last];
      const uint64_t entries = div_up(method2_ns(p.pixel_rate_khz, p.htotal, p.primary.width, p.primary.cpp, kI965SelfRefreshLatency * 100), 64);
      srwm = entries >= 512 ? 1u : static_cast<uint32_t>(512 - entries);
      srwm &= 0x1FFu;
      const int64_t cursor_entries = static_cast<int64_t>(div_up(method2_ns(p.pixel_rate_khz, p.htotal, 64, 4, kI965SelfRefreshLatency * 100), 64)) +
                                     wm::kI965Cursor.guard;
      int64_t value = static_cast<int64_t>(wm::kI965Cursor.fifo_size) - cursor_entries;
      value = value > wm::kI965Cursor.max_wm ? wm::kI965Cursor.max_wm : value;
      cursor_sr = static_cast<uint32_t>(value <= 0 ? wm::kI965Cursor.default_wm : value);
      plan.cxsr = platform == Platform::I965GM;
    }
    plan.add(reg::kDspfw1, (srwm << 23) | (8u << 16) | (8u << 8) | 8u);
    plan.add(reg::kDspfw2, (8u << 8) | 8u);
    plan.add(reg::kDspfw3, (cursor_sr & 0x3Fu) << 24);
    return plan;
  }
  return {};
}

// --- G4x

namespace {

uint16_t g4x_fifo(uint8_t plane, G4xLevel level) {
  if (plane == 2) return 63;
  if (plane == 0) return level == G4xLevel::Normal ? 127 : 511;
  return level == G4xLevel::Normal ? 127 : 0;
}

const WmPlane& plane_of(const WmPipe& pipe, uint8_t plane) { return plane == 0 ? pipe.primary : (plane == 1 ? pipe.sprite : pipe.cursor); }

}  // namespace

Optional<uint16_t> g4x_plane_wm(const WmPipe& pipe, uint8_t plane, G4xLevel level) {
  if (plane > 2) [[unlikely]] return {};
  const WmPlane& p = plane_of(pipe, plane);
  const uint16_t fifo = g4x_fifo(plane, level);
  if (!pipe.active || !p.enabled || pipe.pixel_rate_khz == 0) return uint16_t{0};
  uint32_t cpp = p.cpp;
  if (plane == 0 && level != G4xLevel::Normal && cpp < 4) cpp = 4;
  const uint32_t latency_ns = kG4xLatency[static_cast<uint8_t>(level)] * 100;
  uint64_t bytes;
  if (plane == 2) {
    bytes = method2_ns(pipe.pixel_rate_khz, pipe.htotal, p.width, cpp, latency_ns);
  } else if (plane == 0 && level == G4xLevel::Normal) {
    bytes = method1_ns(pipe.pixel_rate_khz, cpp, latency_ns);
  } else {
    const uint64_t small = method1_ns(pipe.pixel_rate_khz, cpp, latency_ns);
    const uint64_t large = method2_ns(pipe.pixel_rate_khz, pipe.htotal, p.width, cpp, latency_ns);
    bytes = small < large ? small : large;
  }
  // TLB miss allowance: max(0, fifo_size * 64 - width * cpp * 8).
  const uint64_t fifo_bytes = uint64_t{fifo} * 64;
  const uint64_t line_bytes = uint64_t{p.width} * cpp * 8;
  bytes += fifo_bytes > line_bytes ? fifo_bytes - line_bytes : 0;
  const uint64_t value = div_up(bytes, 64) + 2;
  if (value > fifo) return {};
  return static_cast<uint16_t>(value);
}

Optional<uint16_t> g4x_fbc_wm(const WmPipe& pipe, uint16_t primary_wm, G4xLevel level) {
  if (level == G4xLevel::Normal) [[unlikely]] return {};
  const uint64_t line = uint64_t{pipe.primary.width} * pipe.primary.cpp;
  if (line == 0) [[unlikely]] return {};
  const uint64_t value = div_up(uint64_t{primary_wm} * 64, line) + 2;
  if (value > (level == G4xLevel::SelfRefresh ? 7u : 15u)) return {};
  return static_cast<uint16_t>(value);
}

Optional<WmPlan> compute_g4x_watermarks(ArrayView<const WmPipe> pipes) {
  if (pipes.size() > 2) [[unlikely]] return {};
  WmPlan plan;
  G4xPlaneValues normal[2];
  for (size_t i = 0; i < pipes.size(); ++i) {
    uint16_t* out[3] = {&normal[i].primary, &normal[i].sprite, &normal[i].cursor};
    for (uint8_t plane = 0; plane < 3; ++plane) {
      const Optional<uint16_t> value = g4x_plane_wm(pipes[i], plane, G4xLevel::Normal);
      if (!value.has_value()) [[unlikely]] {
        plan.level0_overflow = true;
        *out[plane] = g4x_fifo(plane, G4xLevel::Normal);
      } else {
        *out[plane] = *value;
      }
    }
  }
  size_t last = 0;
  const bool single = count_active(pipes, &last) == 1;
  uint16_t sr = 0, sr_cursor = 0, hpll = 0, hpll_cursor = 0, fbc_sr = 0, fbc_hpll = 0;
  bool sr_ok = false, hpll_ok = false, fbc_ok = false;
  if (single && primary_active(pipes[last]) && !pipes[last].sprite.enabled) {
    const WmPipe& p = pipes[last];
    const Optional<uint16_t> sr_primary = g4x_plane_wm(p, 0, G4xLevel::SelfRefresh);
    const Optional<uint16_t> sr_cur = g4x_plane_wm(p, 2, G4xLevel::SelfRefresh);
    sr_ok = sr_primary.has_value() && sr_cur.has_value();
    if (sr_ok) {
      sr = *sr_primary;
      sr_cursor = *sr_cur;
      const Optional<uint16_t> hpll_primary = g4x_plane_wm(p, 0, G4xLevel::HpllOff);
      const Optional<uint16_t> hpll_cur = g4x_plane_wm(p, 2, G4xLevel::HpllOff);
      hpll_ok = hpll_primary.has_value() && hpll_cur.has_value();
      if (hpll_ok) {
        hpll = *hpll_primary;
        hpll_cursor = *hpll_cur;
      }
      if (p.fbc) {
        const Optional<uint16_t> f_sr = g4x_fbc_wm(p, sr, G4xLevel::SelfRefresh);
        const Optional<uint16_t> f_hpll = hpll_ok ? g4x_fbc_wm(p, hpll, G4xLevel::HpllOff) : Optional<uint16_t>{};
        fbc_ok = f_sr.has_value() && (!hpll_ok || f_hpll.has_value());
        if (fbc_ok) {
          fbc_sr = *f_sr;
          fbc_hpll = hpll_ok ? *f_hpll : 0;
        }
      }
    }
  }
  plan.add(reg::kDspfw1, (uint32_t{sr} & 0x1FFu) << 23 | (uint32_t{normal[1].cursor} & 0x3Fu) << 16 |
                             (uint32_t{normal[1].primary} & 0x7Fu) << 8 | (uint32_t{normal[0].primary} & 0x7Fu));
  plan.add(reg::kDspfw2, (fbc_ok ? 1u << 31 : 0u) | (uint32_t{fbc_sr} & 0x7u) << 28 | (uint32_t{fbc_hpll} & 0xFu) << 24 |
                             (uint32_t{normal[1].sprite} & 0x7Fu) << 16 | (uint32_t{normal[0].cursor} & 0x3Fu) << 8 |
                             (uint32_t{normal[0].sprite} & 0x7Fu));
  plan.add(reg::kDspfw3, (hpll_ok ? 1u << 31 : 0u) | (uint32_t{sr_cursor} & 0x3Fu) << 24 | (uint32_t{hpll_cursor} & 0x3Fu) << 16 |
                             (uint32_t{hpll} & 0x1FFu));
  plan.cxsr = sr_ok;
  return plan;
}

// --- Ironlake to Broadwell

Optional<IlkLatencies> decode_ilk_latencies(Platform platform, uint16_t mltr, uint64_t sskpd) {
  IlkLatencies out;
  uint16_t raw[5] = {};
  switch (platform) {
    case Platform::Ironlake:
      raw[1] = mltr & 0x3F;
      raw[2] = (mltr >> 8) & 0x3F;
      out.levels = 3;
      break;
    case Platform::SandyBridge:
    case Platform::IvyBridge:
      for (uint32_t i = 0; i < 4; ++i) raw[i] = static_cast<uint16_t>((sskpd >> (8 * i)) & 0x3F);
      if (platform == Platform::SandyBridge) {
        // Raise every latency to at least 1.2 us (level 0) and 1.5 us (levels 1 and up); LP3 is not used.
        raw[0] = raw[0] < 12 ? 12 : raw[0];
        for (uint32_t i = 1; i < 4; ++i) raw[i] = raw[i] < 3 ? 3 : raw[i];
        out.levels = 3;
      } else {
        out.levels = 4;
      }
      break;
    case Platform::Haswell:
    case Platform::Broadwell:
      raw[0] = static_cast<uint16_t>((sskpd >> 56) & 0xFF);
      if (raw[0] == 0) raw[0] = static_cast<uint16_t>(sskpd & 0xF);
      raw[1] = static_cast<uint16_t>((sskpd >> 4) & 0xFF);
      raw[2] = static_cast<uint16_t>((sskpd >> 12) & 0xFF);
      raw[3] = static_cast<uint16_t>((sskpd >> 20) & 0x1FF);
      raw[4] = static_cast<uint16_t>((sskpd >> 32) & 0x1FF);
      out.levels = raw[4] != 0 ? 5 : 4;
      break;
    default: return {};
  }
  for (uint32_t i = 0; i < 5; ++i) {
    const uint32_t value = i == 0 ? raw[0] : raw[i] * 5u;
    out.primary[i] = out.sprite[i] = out.cursor[i] = static_cast<uint16_t>(value);
    out.raw[i] = static_cast<uint8_t>(raw[i] > 0x7F ? 0x7F : raw[i]);
  }
  if (platform == Platform::Ironlake) {
    out.primary[0] = 7;
    out.sprite[0] = out.cursor[0] = 13;
    out.raw[0] = 0;
  }
  return out;
}

Optional<IlkLatencies> read_ilk_latencies(const DisplayIo& io) {
  const Platform p = io.platform();
  if (p == Platform::Ironlake) return decode_ilk_latencies(p, io.mmio().read16(reg::kMltrIlk.offset), 0);
  if (p == Platform::SandyBridge || p == Platform::IvyBridge) return decode_ilk_latencies(p, 0, io.mmio().read32(reg::kMchSskpd.offset));
  if (p == Platform::Haswell || p == Platform::Broadwell) {
    const uint64_t low = io.mmio().read32(reg::kMchSskpd.offset);
    const uint64_t high = io.mmio().read32(reg::kMchSskpd.offset + 4);
    return decode_ilk_latencies(p, 0, high << 32 | low);
  }
  return {};
}

namespace {

bool is_ilk_wm(Platform p) {
  return p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge || p == Platform::Haswell || p == Platform::Broadwell;
}

uint16_t clamp16(uint64_t value) { return static_cast<uint16_t>(value > 0xFFFF ? 0xFFFF : value); }

uint16_t ilk_value(uint64_t bytes) { return clamp16(div_up(bytes, 64) + 2); }

struct IlkLp {
  IlkLevel level[5];
  bool fbc_wm_enabled = true;
  uint32_t enabled_levels = 0;
};

IlkLp ilk_merge(const Chip& chip, const IlkLatencies& latencies, ArrayView<const WmPipe> pipes, uint32_t active, bool sprites,
                bool scaled, bool partition_5_6) {
  IlkLp out;
  const Platform p = chip.platform;
  const bool pre_hsw = p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge;
  const bool gen5_6 = p == Platform::Ironlake || p == Platform::SandyBridge;
  uint32_t max_level = latencies.levels > 0 ? latencies.levels - 1u : 0u;
  if (active == 0 || (pre_hsw && active > 1) || scaled) max_level = 0;
  if (gen5_6 && sprites && max_level > 1) max_level = 1;
  out.fbc_wm_enabled = p != Platform::Ironlake;
  for (uint8_t level = 1; level <= max_level; ++level) {
    IlkLevel merged;
    merged.enable = true;
    for (const WmPipe& pipe : pipes) {
      if (!pipe.active) continue;
      const IlkLevel v = ilk_pipe_level(latencies, level, pipe);
      merged.enable = merged.enable && v.enable;
      merged.primary = v.primary > merged.primary ? v.primary : merged.primary;
      merged.sprite = v.sprite > merged.sprite ? v.sprite : merged.sprite;
      merged.cursor = v.cursor > merged.cursor ? v.cursor : merged.cursor;
      merged.fbc = v.fbc > merged.fbc ? v.fbc : merged.fbc;
    }
    const IlkMaxima max = ilk_maxima(chip, level, active, sprites, partition_5_6);
    const bool fits = merged.primary <= max.primary && merged.sprite <= max.sprite && merged.cursor <= max.cursor;
    if (!merged.enable || !fits) break;   // this level and every higher one stay off
    if (merged.fbc > max.fbc) {
      out.fbc_wm_enabled = false;
      merged.fbc = 0;
    }
    out.level[level] = merged;
    out.enabled_levels = level;
  }
  return out;
}

}  // namespace

IlkMaxima ilk_maxima(const Chip& chip, uint8_t level, uint32_t active_pipes, bool sprites_enabled, bool partition_5_6) {
  const Platform p = chip.platform;
  const bool gen5_6 = p == Platform::Ironlake || p == Platform::SandyBridge;
  const bool bdw = p == Platform::Broadwell;
  uint32_t fifo = bdw ? 3072 : (gen5_6 ? 512 : 768);
  const uint32_t pipes = capabilities(chip).pipes;
  if ((level == 0 || active_pipes > 1) && pipes > 0) {
    fifo /= pipes;
    if (gen5_6) fifo /= 2;
  }
  uint32_t primary_fifo = fifo, sprite_fifo = fifo;
  if (sprites_enabled) {
    if (level > 0 && partition_5_6) {
      // The document gives the primary 5/6 of the FIFO with the 5/6 partition, the sprite the rest.
      primary_fifo = fifo * 5 / 6;
      sprite_fifo = fifo - primary_fifo;
    } else {
      primary_fifo = sprite_fifo = fifo / 2;
    }
  } else {
    sprite_fifo = 0;
  }
  IlkMaxima m;
  const uint32_t primary_reg = level == 0 ? (bdw ? 255u : 127u) : (bdw ? 2047u : (gen5_6 ? 511u : 1023u));
  const uint32_t sprite_reg = level == 0 ? (bdw ? 255u : 127u) : (bdw ? 2047u : (gen5_6 ? 255u : 1023u));
  m.primary = static_cast<uint16_t>(primary_fifo < primary_reg ? primary_fifo : primary_reg);
  m.sprite = static_cast<uint16_t>(sprite_fifo < sprite_reg ? sprite_fifo : sprite_reg);
  m.cursor = static_cast<uint16_t>(gen5_6 ? (level == 0 ? 31 : 63) : (level == 0 ? 63 : 255));
  m.fbc = static_cast<uint16_t>(level == 0 ? 0 : (bdw ? 31 : 15));
  return m;
}

IlkLevel ilk_pipe_level(const IlkLatencies& latencies, uint8_t level, const WmPipe& pipe) {
  IlkLevel out;
  if (level >= 5 || latencies.primary[level] == 0 || !pipe.active || pipe.pixel_rate_khz == 0) return out;
  out.enable = true;
  const uint32_t clock = pipe.pixel_rate_khz;
  if (pipe.primary.enabled) {
    const uint32_t ns = latencies.primary[level] * 100u;
    uint64_t bytes = method1_ns(clock, pipe.primary.cpp, ns);
    if (level > 0) {
      const uint64_t m2 = method2_ns(clock, pipe.htotal, pipe.primary.width, pipe.primary.cpp, ns);
      bytes = m2 < bytes ? m2 : bytes;
    }
    out.primary = ilk_value(bytes);
    const uint64_t line = uint64_t{pipe.primary.width} * pipe.primary.cpp;
    out.fbc = line == 0 ? 0 : clamp16(div_up(uint64_t{out.primary} * 64, line) + 2);
  }
  if (pipe.sprite.enabled) {
    const uint32_t ns = latencies.sprite[level] * 100u;
    const uint64_t m1 = method1_ns(clock, pipe.sprite.cpp, ns);
    const uint64_t m2 = method2_ns(clock, pipe.htotal, pipe.sprite.width, pipe.sprite.cpp, ns);
    out.sprite = ilk_value(m1 < m2 ? m1 : m2);
  }
  if (pipe.cursor.enabled) {
    out.cursor = ilk_value(method2_ns(clock, pipe.htotal, pipe.cursor.width, pipe.cursor.cpp, latencies.cursor[level] * 100u));
  }
  return out;
}

Optional<IlkWatermarks> compute_ilk_watermarks(const Chip& chip, const IlkLatencies& latencies, ArrayView<const WmPipe> pipes) {
  const Platform p = chip.platform;
  if (!is_ilk_wm(p) || pipes.size() > capabilities(chip).pipes || pipes.size() > 3 || latencies.levels == 0) [[unlikely]] return {};
  IlkWatermarks out;
  uint32_t active = 0;
  bool sprites = false, scaled = false;
  for (const WmPipe& pipe : pipes) {
    if (!pipe.active) continue;
    ++active;
    sprites = sprites || pipe.sprite.enabled;
    scaled = scaled || (pipe.sprite.enabled && pipe.sprite_scaled);
  }
  // Level 0 per pipe.
  const IlkMaxima max0 = ilk_maxima(chip, 0, active, sprites, false);
  for (size_t i = 0; i < pipes.size(); ++i) {
    IlkLevel v = ilk_pipe_level(latencies, 0, pipes[i]);
    if (v.primary > max0.primary || v.sprite > max0.sprite || v.cursor > max0.cursor) [[unlikely]] {
      out.level0_overflow = true;
      v.primary = v.primary > max0.primary ? max0.primary : v.primary;
      v.sprite = v.sprite > max0.sprite ? max0.sprite : v.sprite;
      v.cursor = v.cursor > max0.cursor ? max0.cursor : v.cursor;
    }
    out.wm0[i] = uint32_t{v.primary} << 16 | uint32_t{v.sprite} << 8 | v.cursor;
  }
  // Low-power levels, with the 5/6 partition tried where it exists.
  IlkLp lp = ilk_merge(chip, latencies, pipes, active, sprites, scaled, false);
  const bool ivb_plus = p == Platform::IvyBridge || p == Platform::Haswell || p == Platform::Broadwell;
  if (ivb_plus && active == 1 && sprites) {
    const IlkLp lp56 = ilk_merge(chip, latencies, pipes, active, sprites, scaled, true);
    if (lp56.enabled_levels > lp.enabled_levels) {
      lp = lp56;
      out.partition_5_6 = true;
    }
  }
  out.fbc_wm_disabled = !lp.fbc_wm_enabled;
  const bool hsw = p == Platform::Haswell || p == Platform::Broadwell;
  const bool gen5_6 = p == Platform::Ironlake || p == Platform::SandyBridge;
  const uint32_t fbc_shift = p == Platform::Broadwell ? 19 : 20;
  const uint8_t map_with_4[3] = {1, 3, 4};
  const uint8_t map_plain[3] = {1, 2, 3};
  const uint8_t* map = latencies.levels == 5 ? map_with_4 : map_plain;
  for (uint32_t n = 0; n < 3; ++n) {
    const uint8_t level = map[n];
    out.lp_levels[n] = level;
    if (level >= latencies.levels || level > lp.enabled_levels) continue;
    const IlkLevel& v = lp.level[level];
    const uint32_t latency = hsw ? level * 2u : latencies.raw[level];
    out.lp[n] = kLpEnable | (latency & 0x7Fu) << 24 | (uint32_t{v.fbc} & (p == Platform::Broadwell ? 0x1Fu : 0xFu)) << fbc_shift |
                (uint32_t{v.primary} & 0x7FFu) << 8 | (uint32_t{v.cursor} & 0xFFu);
    if (n == 0 || !gen5_6) out.lp_sprite[n] = (uint32_t{v.sprite} & 0x7FFu) | (gen5_6 ? kLpEnable : 0u);
  }
  return out;
}

DisplayStatus write_ilk_watermarks(const DisplayIo& io, const IlkWatermarks& w) {
  const Platform p = io.platform();
  if (!is_ilk_wm(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const reg::Reg* lp[3] = {&reg::kWm1LpIlk, &reg::kWm2LpIlk, &reg::kWm3LpIlk};
  uint32_t current[3];
  for (uint32_t n = 0; n < 3; ++n) current[n] = io.read(*lp[n]);
  if ((current[0] & current[1] & current[2]) == 0xFFFFFFFFu) [[unlikely]] return DisplayStatus::DeviceGone;
  // 1. Disable every LP level that changes, from LP3 down.
  for (int n = 2; n >= 0; --n) {
    if (current[n] != w.lp[n] && (current[n] & kLpEnable) != 0) io.write(*lp[n], current[n] & ~kLpEnable);
  }
  // 2. WM0 of each changed pipe.
  const uint32_t pipes = capabilities(io.chip()).pipes;
  for (uint32_t pipe = 0; pipe < pipes && pipe < 3; ++pipe) {
    if (io.read(reg::kWm0PipeIlk, pipe) != w.wm0[pipe]) io.write(reg::kWm0PipeIlk, w.wm0[pipe], pipe);
  }
  // 3. The data partition.
  if (p == Platform::Haswell || p == Platform::Broadwell) {
    (void)io.modify(reg::kWmMisc, kWmMiscDataPartition56, w.partition_5_6 ? kWmMiscDataPartition56 : 0);
  } else {
    (void)io.modify(reg::kDispArbCtl2, kDispDataPartition56, w.partition_5_6 ? kDispDataPartition56 : 0);
  }
  // 4. The FBC watermark switch.
  (void)io.modify(kDispArbCtl, kDispFbcWmDisable, w.fbc_wm_disabled ? kDispFbcWmDisable : 0);
  // 5. Sprite LP registers (WM2S/WM3S from Ivy Bridge).
  io.write(reg::kWm1sLpIlk, w.lp_sprite[0]);
  if (p != Platform::Ironlake && p != Platform::SandyBridge) {
    io.write(reg::kWm2sLpIvb, w.lp_sprite[1]);
    io.write(reg::kWm3sLpIvb, w.lp_sprite[2]);
  }
  // 6. The LP registers.
  for (uint32_t n = 0; n < 3; ++n) io.write(*lp[n], w.lp[n]);
  return DisplayStatus::Ok;
}

uint32_t linetime_value(uint32_t htotal, uint32_t pixel_rate_khz, uint32_t cdclk_khz) {
  auto line = [htotal](uint32_t clock) -> uint32_t {
    if (clock == 0) [[unlikely]] return 0x1FF;
    const uint64_t value = (uint64_t{htotal} * 8000 + clock / 2) / clock;
    return value > 0x1FF ? 0x1FFu : static_cast<uint32_t>(value);
  };
  return line(pixel_rate_khz) | line(cdclk_khz) << 16;
}

DisplayStatus write_linetime(const DisplayIo& io, uint8_t pipe, uint32_t htotal, uint32_t pixel_rate_khz, uint32_t cdclk_khz) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= capabilities(io.chip()).pipes || pixel_rate_khz == 0 || cdclk_khz == 0 || htotal == 0) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  io.write(reg::kWmLinetime, linetime_value(htotal, pixel_rate_khz, cdclk_khz), pipe);
  return DisplayStatus::Ok;
}

// --- Plans and CxSR

DisplayStatus write_watermark_plan(const DisplayIo& io, const WmPlan& plan) {
  if (plan.count > WmPlan::kMaxWrites) [[unlikely]] return DisplayStatus::InvalidArgument;
  for (uint32_t i = 0; i < plan.count; ++i) {
    const WmRegisterWrite& w = plan.writes[i];
    if (w.mask == 0xFFFFFFFFu) {
      io.write(w.reg, w.value, w.index);
    } else {
      (void)io.modify(w.reg, w.mask, w.value & w.mask, w.index);
    }
  }
  return DisplayStatus::Ok;
}

bool has_cxsr(Platform p) {
  return p == Platform::I945G || p == Platform::I945GM || p == Platform::I915GM || p == Platform::I965GM || is_g4x(p) ||
         p == Platform::Pineview || is_vlv_or_chv(p);
}

DisplayStatus set_cxsr(const DisplayIo& io, bool enable, bool* was_enabled) {
  const Platform p = io.platform();
  bool previous = false;
  if (p == Platform::I945G || p == Platform::I945GM) {
    previous = (io.read(reg::kFwBlcSelf) & reg::kFwBlcSelfEn) != 0;
    io.write(reg::kFwBlcSelf, reg::kFwBlcSelfEnMask | (enable ? reg::kFwBlcSelfEn : 0u));
    io.post(reg::kFwBlcSelf);
  } else if (p == Platform::I915GM) {
    previous = (io.read(kInstpm) & kInstpmSelfEnable) != 0;
    io.write(kInstpm, kInstpmSelfEnable << 16 | (enable ? kInstpmSelfEnable : 0u));
    io.post(kInstpm);
  } else if (p == Platform::I965GM || is_g4x(p)) {
    previous = (io.read(reg::kFwBlcSelf) & reg::kFwBlcSelfEn) != 0;
    io.write(reg::kFwBlcSelf, enable ? reg::kFwBlcSelfEn : 0u);
    io.post(reg::kFwBlcSelf);
  } else if (p == Platform::Pineview) {
    previous = (io.read(reg::kDspfw3) & kPineviewSelfRefreshEnable) != 0;
    (void)io.modify(reg::kDspfw3, kPineviewSelfRefreshEnable, enable ? kPineviewSelfRefreshEnable : 0u);
    io.post(reg::kDspfw3);
  } else if (is_vlv_or_chv(p)) {
    previous = (io.read(reg::kFwBlcSelfVlv) & reg::kFwBlcSelfEn) != 0;
    io.write(reg::kFwBlcSelfVlv, enable ? reg::kFwBlcSelfEn : 0u);
    io.post(reg::kFwBlcSelfVlv);
  } else [[unlikely]] {
    return DisplayStatus::WrongPlatform;
  }
  if (was_enabled) *was_enabled = previous;
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
