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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvWatermarks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyWatermarks.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t div_up(uint64_t value, uint32_t divisor) { return static_cast<uint32_t>((value + divisor - 1) / divisor); }

// A 9-bit plane value: the low 8 bits in a DSPFW field, bit 8 in DSPHOWM.
constexpr uint32_t low8(uint32_t value) { return value & 0xFFu; }
constexpr uint32_t bit8(uint32_t value) { return (value >> 8) & 1u; }

// DSPHOWM bit 8 positions (companion register table).
inline constexpr uint8_t kHowmPlane[3] = {0, 12, 21};
inline constexpr uint8_t kHowmSprite0[3] = {4, 16, 22};
inline constexpr uint8_t kHowmSprite1[3] = {8, 20, 23};
inline constexpr uint8_t kHowmSrShift = 24;   // SR bits 10:9 at 25:24
// DSPARB2 ninth bits of the sprite start offsets (sprite A..F).
inline constexpr uint8_t kArb2Sprite0[3] = {0, 8, 16};
inline constexpr uint8_t kArb2Sprite1[3] = {4, 12, 20};

}  // namespace

uint8_t vlv_wm::levels(Platform platform) { return platform == Platform::Cherryview ? 3 : 1; }

uint16_t vlv_wm::sr_fifo(Platform platform) { return static_cast<uint16_t>((platform == Platform::Cherryview ? 3u : 2u) * 512u - 1u); }

uint32_t vlv_wm::plane_wm(const VlvPipe& pipe, const VlvPlane& plane, VlvLevel level) {
  if (!pipe.active || !plane.enabled || pipe.htotal == 0) return 0;
  const uint64_t bytes = wm::method2(pipe.pixel_rate_khz, pipe.htotal, plane.width, plane.cpp, kLatency01us[static_cast<uint8_t>(level)]);
  return div_up(bytes, kCachelineBytes);
}

VlvFifoSplit vlv_fifo_split(const VlvPipe& pipe) {
  VlvFifoSplit split;
  if (!pipe.active) return split;
  const VlvPlane* planes[3] = {&pipe.primary, &pipe.sprite0, &pipe.sprite1};
  uint64_t rate[3] = {};
  uint64_t total = 0;
  uint32_t active = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    rate[i] = planes[i]->enabled ? uint64_t{pipe.pixel_rate_khz} * planes[i]->cpp : 0;
    total += rate[i];
    active += planes[i]->enabled ? 1u : 0u;
  }
  if (total == 0) return split;   // nothing fetches: everything to the primary

  // Sprite 1 needs a sprite 0 FIFO of at least one entry.
  const uint32_t sprite0_extra = (!pipe.sprite0.enabled && pipe.sprite1.enabled) ? 1u : 0u;
  const uint32_t available = vlv_wm::kFifoSize - sprite0_extra;
  uint32_t size[3] = {};
  uint32_t left = available;
  for (uint32_t i = 0; i < 3; ++i) {
    size[i] = static_cast<uint32_t>(uint64_t{available} * rate[i] / total);
    left -= size[i];
  }
  size[1] += sprite0_extra;
  // The remainder, spread over the enabled planes.
  const uint32_t extra = active == 0 ? 0 : div_up(left, active);
  for (uint32_t i = 0; i < 3; ++i) {
    if (!planes[i]->enabled) continue;
    const uint32_t add = extra < left ? extra : left;
    size[i] += add;
    left -= add;
  }
  split.primary = static_cast<uint16_t>(size[0]);
  split.sprite0 = static_cast<uint16_t>(size[1]);
  split.sprite1 = static_cast<uint16_t>(size[2]);
  return split;
}

Optional<VlvWatermarks> compute_vlv_watermarks(Platform platform, ArrayView<const VlvPipe> pipes) {
  if (!is_vlv_or_chv(platform)) [[unlikely]] return {};
  const uint32_t platform_pipes = platform == Platform::Cherryview ? 3u : 2u;
  if (pipes.size() > platform_pipes) [[unlikely]] return {};

  VlvWatermarks out;
  uint32_t active_pipes = 0;
  int32_t only_pipe = -1;
  for (size_t i = 0; i < pipes.size(); ++i) {
    out.fifo[i] = vlv_fifo_split(pipes[i]);
    if (pipes[i].active) {
      ++active_pipes;
      only_pipe = static_cast<int32_t>(i);
    }
  }

  // The deepest level whose values fit on every active pipe (PM2 is always taken; when it does not fit it is clamped).
  auto fits = [&](size_t i, VlvLevel level) {
    const VlvPipe& p = pipes[i];
    if (!p.active) return true;
    const VlvFifoSplit& f = out.fifo[i];
    const uint32_t primary = vlv_wm::plane_wm(p, p.primary, level);
    const uint32_t sprite0 = vlv_wm::plane_wm(p, p.sprite0, level);
    const uint32_t sprite1 = vlv_wm::plane_wm(p, p.sprite1, level);
    const uint32_t cursor = vlv_wm::plane_wm(p, p.cursor, level);
    return primary <= f.primary && sprite0 <= f.sprite0 && sprite1 <= f.sprite1 && cursor <= vlv_wm::kCursorFifo &&
           primary <= vlv_wm::kMaxPlaneWm && sprite0 <= vlv_wm::kMaxPlaneWm && sprite1 <= vlv_wm::kMaxPlaneWm;
  };
  uint8_t level = 0;
  if (active_pipes == 1) {
    for (uint8_t l = 1; l < vlv_wm::levels(platform); ++l) {
      if (!fits(static_cast<size_t>(only_pipe), static_cast<VlvLevel>(l))) break;
      level = l;
    }
  }
  for (size_t i = 0; i < pipes.size(); ++i) {
    if (!fits(i, VlvLevel::Pm2)) out.overflow = true;
  }
  out.level = static_cast<VlvLevel>(level);
  out.pm5 = level >= static_cast<uint8_t>(VlvLevel::Pm5);
  out.ddr_dvfs = level >= static_cast<uint8_t>(VlvLevel::DdrDvfs);

  // Register values: free entries = FIFO - wm (clamped at 0 when a PM2 value overflowed).
  auto inverted = [](uint32_t fifo, uint32_t wm) { return static_cast<uint16_t>(wm >= fifo ? 0 : fifo - wm); };
  uint32_t sr_wm = 0, sr_cursor_wm = 0;
  const VlvPipe idle;
  for (size_t i = 0; i < platform_pipes; ++i) {   // a pipe not given is idle: every plane at its FIFO size
    const VlvPipe& p = i < pipes.size() ? pipes[i] : idle;
    const VlvFifoSplit& f = out.fifo[i];
    const uint32_t primary = vlv_wm::plane_wm(p, p.primary, out.level);
    const uint32_t sprite0 = vlv_wm::plane_wm(p, p.sprite0, out.level);
    const uint32_t sprite1 = vlv_wm::plane_wm(p, p.sprite1, out.level);
    const uint32_t cursor = vlv_wm::plane_wm(p, p.cursor, out.level);
    out.pipe[i].primary = inverted(f.primary, primary);
    out.pipe[i].sprite0 = inverted(f.sprite0, sprite0);
    out.pipe[i].sprite1 = inverted(f.sprite1, sprite1);
    out.pipe[i].cursor = inverted(vlv_wm::kCursorFifo, cursor);
    if (p.active) {
      const uint32_t largest = primary > sprite0 ? (primary > sprite1 ? primary : sprite1) : (sprite0 > sprite1 ? sprite0 : sprite1);
      sr_wm = largest > sr_wm ? largest : sr_wm;
      sr_cursor_wm = cursor > sr_cursor_wm ? cursor : sr_cursor_wm;
    }
  }
  const uint16_t sr_fifo = vlv_wm::sr_fifo(platform);
  out.sr_plane = inverted(sr_fifo, sr_wm);
  out.sr_cursor = inverted(vlv_wm::kCursorFifo, sr_cursor_wm);

  // CxSR (12.19): one active pipe, not pipe C, one plane besides the cursor, and the values fit.
  if (active_pipes == 1 && only_pipe != 2 && !out.overflow) {
    const VlvPipe& p = pipes[static_cast<size_t>(only_pipe)];
    const uint32_t planes = (p.primary.enabled ? 1u : 0u) + (p.sprite0.enabled ? 1u : 0u) + (p.sprite1.enabled ? 1u : 0u);
    out.cxsr = planes == 1 && sr_wm <= sr_fifo && sr_cursor_wm <= vlv_wm::kCursorFifo;
  }
  return out;
}

DisplayStatus write_vlv_watermarks(const DisplayIo& io, const VlvWatermarks& w) {
  const Platform p = io.platform();
  if (!is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const bool chv = p == Platform::Cherryview;
  const uint32_t pipes = chv ? 3u : 2u;

  // FIFO split: sprite 0 starts after the primary, sprite 1 after sprite 0 (9-bit offsets, ninth bit in DSPARB2).
  uint32_t arb = io.read(reg::kDsparb);
  uint32_t arb2 = io.read(reg::kDsparb2);
  uint32_t arb3 = chv ? io.read(reg::kDsparb3) : 0;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    const uint32_t start0 = w.fifo[pipe].primary;
    const uint32_t start1 = uint32_t{w.fifo[pipe].primary} + w.fifo[pipe].sprite0;
    const uint32_t fields = low8(start0) | low8(start1) << 8;
    if (pipe < 2) {
      const uint32_t shift = 16 * pipe;
      arb = (arb & ~(0xFFFFu << shift)) | fields << shift;
    } else {
      arb3 = (arb3 & ~0xFFFFu) | fields;
    }
    arb2 = (arb2 & ~(1u << kArb2Sprite0[pipe] | 1u << kArb2Sprite1[pipe])) | bit8(start0) << kArb2Sprite0[pipe] |
           bit8(start1) << kArb2Sprite1[pipe];
  }
  io.write(reg::kDsparb, arb);
  io.write(reg::kDsparb2, arb2);
  if (chv) io.write(reg::kDsparb3, arb3);

  // Drain latency of every plane.
  const uint32_t ddl = vlv_wm::kDrainLatency << 24 | vlv_wm::kDrainLatency << 16 | vlv_wm::kDrainLatency << 8 | vlv_wm::kDrainLatency;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) io.write(reg::kVlvDdl, ddl, pipe);

  io.write(reg::kDsphowm, 0);
  io.write(reg::kDsphowm1, 0);
  io.write(reg::kDspfw4, 0);
  io.write(reg::kDspfw5, 0);
  io.write(reg::kDspfw6, 0);

  const VlvPipeWatermarks& a = w.pipe[0];
  const VlvPipeWatermarks& b = w.pipe[1];
  io.write(reg::kDspfw1, (uint32_t{w.sr_plane} & 0x1FFu) << 23 | (uint32_t{b.cursor} & 0x3Fu) << 16 | low8(b.primary) << 8 | low8(a.primary));
  io.write(reg::kDspfw2, low8(a.sprite1) << 16 | (uint32_t{a.cursor} & 0x3Fu) << 8 | low8(a.sprite0));
  io.write(reg::kDspfw3, (uint32_t{w.sr_cursor} & 0x3Fu) << 24);
  if (chv) {
    const VlvPipeWatermarks& c = w.pipe[2];
    io.write(reg::kDspfw7Chv, low8(b.sprite1) << 16 | low8(b.sprite0));
    io.write(reg::kDspfw8Chv, low8(c.sprite1) << 16 | low8(c.sprite0));
    io.write(reg::kDspfw9Chv, low8(c.primary) << 16 | (uint32_t{c.cursor} & 0x3Fu));
  } else {
    io.write(reg::kDspfw7, low8(b.sprite1) << 16 | low8(b.sprite0));
  }
  uint32_t howm = (uint32_t{w.sr_plane} >> 9 & 3u) << kHowmSrShift;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    howm |= bit8(w.pipe[pipe].primary) << kHowmPlane[pipe] | bit8(w.pipe[pipe].sprite0) << kHowmSprite0[pipe] |
            bit8(w.pipe[pipe].sprite1) << kHowmSprite1[pipe];
  }
  io.write(reg::kDsphowm, howm);
  io.post(reg::kDsphowm);
  return DisplayStatus::Ok;
}

DisplayStatus read_vlv_power_state(const DisplayIo& io, VlvPowerState* state) {
  const Platform p = io.platform();
  if (!is_vlv_or_chv(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  VlvPowerState s;
  s.cxsr = (io.read(reg::kFwBlcSelfVlv) & reg::kFwBlcSelfEn) != 0;
  if (p == Platform::Cherryview) {
    if (io.sideband() == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
    uint32_t sspm = 0, ddr = 0;
    SidebandStatus st = io.sideband()->iosf_read(iosf::kPunit, sb::address(sb::kPunitRegDspsspm), &sspm);
    if (st != SidebandStatus::Ok) [[unlikely]] return from_sideband(st);
    st = io.sideband()->iosf_read(iosf::kPunit, sb::address(sb::kPunitRegDdrSetup2), &ddr);
    if (st != SidebandStatus::Ok) [[unlikely]] return from_sideband(st);
    s.pm5 = (sspm & sb::kDspMaxfifoPm5Enable) != 0;
    s.ddr_dvfs = (ddr & sb::kForceDdrHighFreq) == 0;
  }
  *state = s;
  return DisplayStatus::Ok;
}

DisplayStatus chv_set_ddr_dvfs(const DisplayIo& io, bool enable) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  Sideband* sideband = io.sideband();
  if (sideband == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
  const uint32_t address = sb::address(sb::kPunitRegDdrSetup2);
  const uint32_t mask = sb::kForceDdrHighFreq | sb::kForceDdrLowFreq | sb::kForceDdrFreqReqAck;
  const uint32_t bits = sb::kForceDdrFreqReqAck | (enable ? 0u : sb::kForceDdrHighFreq);
  SidebandStatus st = sideband->iosf_update(iosf::kPunit, address, mask, bits);
  if (st != SidebandStatus::Ok) [[unlikely]] return from_sideband(st);
  // The Punit clears the ACK bit when the request is done (up to 3 ms).
  const uint64_t start = io.time().now_us();
  for (;;) {
    uint32_t value = 0;
    st = sideband->iosf_read(iosf::kPunit, address, &value);
    if (st != SidebandStatus::Ok) [[unlikely]] return from_sideband(st);
    if ((value & sb::kForceDdrFreqReqAck) == 0) return DisplayStatus::Ok;
    if (io.time().now_us() - start >= vlv_wm::kDdrAckTimeoutUs) [[unlikely]] return DisplayStatus::Timeout;
    io.delay_us(vlv_wm::kDdrAckPollUs);
  }
}

DisplayStatus chv_set_pm5(const DisplayIo& io, bool enable) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (io.sideband() == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
  const SidebandStatus st = io.sideband()->iosf_update(iosf::kPunit, sb::address(sb::kPunitRegDspsspm), sb::kDspMaxfifoPm5Enable,
                                                       enable ? sb::kDspMaxfifoPm5Enable : 0u);
  return from_sideband(st);
}

DisplayStatus apply_vlv_watermarks(const DisplayIo& io, const VlvWatermarks& w, IVblankWaiter* vblank, VlvPowerState* state) {
  VlvPowerState now;
  DisplayStatus s = read_vlv_power_state(io, &now);
  if (s != DisplayStatus::Ok) [[unlikely]] return s;
  const bool chv = io.platform() == Platform::Cherryview;
  if (now.cxsr && !w.cxsr && vblank == nullptr) [[unlikely]] return DisplayStatus::WrongState;

  // Lower: DDR DVFS, PM5, then CxSR.
  if (chv && now.ddr_dvfs && !w.ddr_dvfs) {
    s = chv_set_ddr_dvfs(io, false);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
    now.ddr_dvfs = false;
  }
  if (chv && now.pm5 && !w.pm5) {
    s = chv_set_pm5(io, false);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
    now.pm5 = false;
  }
  if (now.cxsr && !w.cxsr) {
    s = set_cxsr(io, false);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
    now.cxsr = false;
    vblank->wait_vblank();
  }

  s = write_vlv_watermarks(io, w);
  if (s != DisplayStatus::Ok) [[unlikely]] return s;

  // Raise in the reverse order: CxSR, PM5, DDR DVFS.
  if (!now.cxsr && w.cxsr) {
    s = set_cxsr(io, true);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
    now.cxsr = true;
  }
  if (chv && !now.pm5 && w.pm5) {
    s = chv_set_pm5(io, true);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
    now.pm5 = true;
  }
  if (chv && !now.ddr_dvfs && w.ddr_dvfs) {
    s = chv_set_ddr_dvfs(io, true);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
    now.ddr_dvfs = true;
  }
  if (state != nullptr) *state = now;
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
