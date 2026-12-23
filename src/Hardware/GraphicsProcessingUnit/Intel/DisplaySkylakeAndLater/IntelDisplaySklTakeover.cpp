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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTakeover.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// TRANS_DDI_FUNC_CTL bpc [22:20]: 0 = 8, 1 = 10, 2 = 6, 3 = 12 (12.5.1); the other codes are reserved.
constexpr uint8_t kBpc[8] = {8, 10, 6, 12, 0, 0, 0, 0};
// EDP input [14:12]: 0 pipe A "always on", 4-7 pipes A-D "on/off"; 1-3 are not defined.
constexpr uint8_t kEdpPipe[8] = {0, kNoPipeAssigned, kNoPipeAssigned, kNoPipeAssigned, 0, 1, 2, 3};
// ICL_PIPE_DSS_CTL1 joiner bits (12.10.4).
constexpr uint32_t kBigJoiner = 1u << 29, kBigPrimary = 1u << 28, kUltraJoiner = 1u << 23, kUltraPrimary = 1u << 22,
                   kUncompressedPrimary = 1u << 21, kUncompressedSecondary = 1u << 20;
}  // namespace

const char* ddi_mode_name(DdiMode mode) {
  switch (mode) {
    case DdiMode::Hdmi: return "HDMI";
    case DdiMode::Dvi: return "DVI";
    case DdiMode::DpSst: return "DP SST";
    case DdiMode::DpMst: return "DP MST";
    case DdiMode::Dp128b132b: return "DP 128b/132b";
    case DdiMode::Reserved: return "reserved";
  }
  return "?";
}

const char* takeover_status_name(TakeoverStatus status) {
  switch (status) {
    case TakeoverStatus::Ok: return "ok";
    case TakeoverStatus::DeviceNotAnswering: return "device not answering";
    case TakeoverStatus::Conflict: return "conflict";
    case TakeoverStatus::PllFailed: return "PLL failed";
  }
  return "?";
}

DdiFunction decode_ddi_func_ctl(const DisplayInfo& info, uint8_t transcoder, uint32_t value) {
  DdiFunction f;
  f.enabled = (value >> 31) & 1u;
  if (info.version >= 12) {
    const uint32_t field = (value >> 27) & 0xFu;   // port + 1, 0 = none
    f.port = field == 0 ? kNoPort : uint8_t(field - 1u);
  } else {
    f.port = uint8_t((value >> 28) & 0x7u);
  }
  const uint32_t mode = (value >> 24) & 0x7u;
  f.mode = mode <= 4 ? DdiMode(mode) : DdiMode::Reserved;
  f.bpc = kBpc[(value >> 20) & 0x7u];
  f.vsync_high = (value >> 17) & 1u;
  f.hsync_high = (value >> 16) & 1u;
  if (transcoder == kTranscoderEdp || transcoder == kTranscoderDsi0 || transcoder == kTranscoderDsi1) f.edp_pipe = kEdpPipe[(value >> 12) & 0x7u];
  if (info.version >= 12 && (f.mode == DdiMode::DpMst || f.mode == DdiMode::Dp128b132b)) f.mst_master = uint8_t((value >> 10) & 0x3u);
  if (f.dp() || (f.mode == DdiMode::Hdmi && info.version >= 14)) f.lanes = uint8_t(((value >> 1) & 0x7u) + 1u);
  return f;
}

const FirmwarePort* FirmwareState::find_port(uint8_t port_index) const {
  for (uint32_t i = 0; i < ports && i < kPortCount; ++i)
    if (port[i].port == port_index) return &port[i];
  return nullptr;
}

uint8_t FirmwareState::active_pipes() const {
  uint8_t mask = 0;
  for (uint32_t p = 0; p < 4; ++p) mask = uint8_t(mask | (pipe[p].active ? 1u << p : 0u));
  return mask;
}

TakeoverStatus IntelDisplaySklTakeover::read_transcoder(uint8_t t, FirmwareTranscoder* out) {
  *out = FirmwareTranscoder();
  if (!info_.has_transcoder(t)) return TakeoverStatus::Ok;
  out->present = true;
  out->ddi_func_ctl = r_.read32(reg::TransDdiFuncCtl(t));
  if (out->ddi_func_ctl == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
  out->function = decode_ddi_func_ctl(info_, t, out->ddi_func_ctl);
  out->running = out->function.enabled && parts_.transcoder.enabled(t);
  if (!out->running) return TakeoverStatus::Ok;
  out->pipe = t == kTranscoderEdp ? out->function.edp_pipe : t;
  if (parts_.transcoder.read_timings(t, &out->timings) != TranscoderStatus::Ok) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
  if (out->function.dp()) out->m_n = parts_.transcoder.read_m_n(t, false);
  return TakeoverStatus::Ok;
}

void IntelDisplaySklTakeover::read_pipe(uint8_t pipe, FirmwarePipe* out) {
  const uint32_t src = r_.read32(reg::Pipesrc(pipe));
  if (src != kAllOnes) {
    out->src_width = ((src >> 16) & 0xFFFFu) + 1u;
    out->src_height = (src & 0xFFFFu) + 1u;
  }
  if (info_.version >= 12) {
    const uint32_t dss = r_.read32(reg::IclPipeDssCtl1(pipe));
    if (dss != kAllOnes) {
      // 12.10.4: bit 31 splitter (eDP MSO), [26:25] 0 two segments, 1 four, [19:16] overlap.
      if (dss & (1u << 31)) out->mso_links = ((dss >> 25) & 3u) == 1u ? 4 : 2, out->mso_overlap = uint8_t((dss >> 16) & 0xFu);
      if (dss & kUncompressedPrimary) out->joiner = JoinerRole::UncompressedPrimary, out->joined_pipes = 2;
      else if (dss & kUncompressedSecondary) out->joiner = JoinerRole::UncompressedSecondary;
      else if ((dss & kBigJoiner) && (dss & kUltraJoiner)) {
        if (dss & kUltraPrimary) out->joiner = JoinerRole::UltraPrimary, out->joined_pipes = 4;
        else out->joiner = JoinerRole::UltraSecondary;
      } else if (dss & kBigJoiner) {
        if (dss & kBigPrimary) out->joiner = JoinerRole::BigPrimary, out->joined_pipes = 2;
        else out->joiner = JoinerRole::BigSecondary;
      }
    }
  }
  const uint8_t planes = info_.planes_per_pipe[pipe] < kTakeoverMaxPlanes ? info_.planes_per_pipe[pipe] : uint8_t(kTakeoverMaxPlanes);
  out->planes = planes;
  for (uint8_t p = 0; p < planes; ++p) {
    FirmwarePipePlane& fp = out->plane[p];
    fp.plane = parts_.planes.read_firmware(pipe, p);
    if (!fp.plane.enabled) continue;
    const uint32_t buf = r_.read32(reg::PlaneBufCfg(pipe, p));
    if (buf == kAllOnes) continue;
    fp.buf_start = uint16_t(reg::kPlaneBufStartMask.take(buf));
    fp.buf_end = uint16_t(reg::kPlaneBufEndMask.take(buf));
  }
}

TakeoverStatus IntelDisplaySklTakeover::read_port(uint8_t port, FirmwareState* state) {
  if (port == kNoPort || state->find_port(port) || state->ports >= kPortCount) return TakeoverStatus::Ok;
  FirmwarePort& fp = state->port[state->ports++];
  fp.port = port;
  if (info_.version >= 14) return read_phy_pll(&fp);   // 14+: the PLL is the PHY's (12.6.5, 12.6.6)
  if (!parts_.pll) return TakeoverStatus::Ok;
  int index = -1;
  const PllStatus routed = parts_.pll->read_routing(port, &index);
  if (routed == PllStatus::DeviceLost) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
  if (routed != PllStatus::Ok || index < 0) return TakeoverStatus::Ok;   // not routed: nothing to keep
  bool enabled = false;
  const PllStatus read = parts_.pll->read_out(uint32_t(index), &fp.state, &enabled);
  if (read == PllStatus::DeviceLost) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
  if (read != PllStatus::Ok) return TakeoverStatus::Ok;   // a state the read-out cannot express: left unknown
  fp.pll = index;
  fp.pll_enabled = enabled;
  fp.port_clock = enabled ? fp.state.port_clock : 0;
  return TakeoverStatus::Ok;
}

TakeoverStatus IntelDisplaySklTakeover::read_phy_pll(FirmwarePort* fp) {
  // A message-bus failure leaves the port's PLL unknown (the mode is then not kept); an all-ones MMIO read is a lost device.
  if (parts_.lt && parts_.lt->is_lt(fp->port)) {
    IntelDisplaySklLtPhy::Readout lt;
    const Cx0Status s = parts_.lt->readout(fp->port, &lt);
    if (lt.valfreq == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
    if (s != Cx0Status::Ok) [[unlikely]] return TakeoverStatus::Ok;
    fp->phy = PhyPll::Lt;
    fp->lt = lt;
    fp->pll_enabled = lt.pll_enabled;
    fp->port_clock = lt.pll_enabled ? lt.port_clock : 0;
    return TakeoverStatus::Ok;
  }
  if (parts_.cx0 && parts_.cx0->is_cx0(fp->port)) {
    Cx0PllReadout cx0;
    const Cx0Status s = parts_.cx0->readout(fp->port, &cx0);
    if (cx0.valfreq == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
    if (s != Cx0Status::Ok) [[unlikely]] return TakeoverStatus::Ok;
    fp->phy = PhyPll::Cx0;
    fp->cx0 = cx0;
    fp->pll_enabled = cx0.pll_enabled || (cx0.thunderbolt && cx0.port_clock != 0);
    fp->port_clock = fp->pll_enabled ? cx0.port_clock : 0;
  }
  return TakeoverStatus::Ok;
}

TakeoverStatus IntelDisplaySklTakeover::read_dsi(FirmwareDsi* out) {
  *out = FirmwareDsi();
  if (info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake) return read_bxt_dsi(out);
  if (info_.version < 11) return TakeoverStatus::Ok;
  // DSI_TRANS_FUNC_CONF (12.15.1): operating mode [29:28] (0/1 command mode), pixel format [18:16].
  constexpr uint32_t kTransFuncConf = 0x6B030, kDsiStride = 0x800;
  for (uint8_t d = 0; d < 2; ++d) {
    const uint8_t t = uint8_t(kTranscoderDsi0 + d);
    if (!info_.has_transcoder(t)) continue;
    const uint32_t func = r_.read32(trans_reg(treg::kDdiFuncCtl, t));
    if (func == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
    const DdiFunction f = decode_ddi_func_ctl(info_, t, func);
    if (!f.enabled || !parts_.transcoder.enabled(t)) continue;
    const uint32_t conf = r_.read32(kTransFuncConf + kDsiStride * d);
    if (conf == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
    if (!out->running) {
      out->running = true;
      out->pipe = f.edp_pipe;
      out->lanes = uint8_t(((func >> 1) & 0x7u) + 1u);
      out->command_mode = ((conf >> 28) & 0x3u) < 2;
      out->pixel_format = uint8_t((conf >> 16) & 0x7u);
      if (parts_.transcoder.read_timings(t, &out->timings) != TranscoderStatus::Ok) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
      out->hactive = (out->timings.htotal & 0xFFFFu) + 1u;
      out->vactive = (out->timings.vtotal & 0xFFFFu) + 1u;
      out->vtotal = ((out->timings.vtotal >> 16) & 0xFFFFu) + 1u;
    }
    out->ports = uint8_t(out->ports | 1u << d);
  }
  return TakeoverStatus::Ok;
}

TakeoverStatus IntelDisplaySklTakeover::read_bxt_dsi(FirmwareDsi* out) {
  using namespace bxtdsi;
  constexpr uint32_t kDsiPllCtl = 0x161000, kDsiPllEnable = 0x46080, kPllLocked = 1u << 30, kRefKhz = 19200;
  const uint32_t pll = r_.read32(kDsiPllEnable);
  if (pll == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
  for (uint8_t p = 0; p < 2; ++p) {
    const uint32_t ready = r_.read32(MipiDeviceReady(p));
    const uint32_t port = r_.read32(BxtMipiPortCtrl(p));
    const uint32_t func = r_.read32(MipiDsiFuncPrg(p));
    if (ready == kAllOnes || port == kAllOnes || func == kAllOnes) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
    // A running port is ready and either scans out (DPI enabled, video mode) or is set up for command mode (a command width).
    const bool command = (func & kCmdModeDataWidthMask.mask()) != 0 && (func & kVidModeFormatMask.mask()) == 0;
    if (!(ready & kDeviceReady.mask()) || (!(port & kDpiEnable.mask()) && !command)) continue;
    if (!out->running) {
      out->running = true;
      out->pipe = uint8_t(kBxtPipeSelectMask.take(r_.read32(MipiCtrl(p))));
      out->lanes = uint8_t(kDataLanesPrgRegMask.take(func));
      out->command_mode = command;
      out->pixel_format = uint8_t(kVidModeFormatMask.take(func));
      out->hactive = r_.read32(BxtMipiTransHactive(p));
      out->vactive = r_.read32(BxtMipiTransVactive(p));
      out->vtotal = r_.read32(BxtMipiTransVtotal(p)) + 1u;
    }
    out->ports = uint8_t(out->ports | 1u << p);
  }
  if (!out->running) return TakeoverStatus::Ok;
  out->pll_ctl = r_.read32(kDsiPllCtl);
  if (pll & kPllLocked) out->link_khz = (out->pll_ctl & 0xFFu) * kRefKhz / 2;
  // Bits per pixel of the video formats: 1 RGB565, 2 RGB666 packed, 3 RGB666 loose, 4 RGB888.
  constexpr uint8_t kBpp[16] = {0, 16, 18, 24, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  const uint32_t bpp = kBpp[out->pixel_format & 0xFu];
  if (bpp != 0 && out->lanes != 0) out->pixel_clock_khz = uint32_t((uint64_t{out->link_khz} * out->lanes + bpp / 2) / bpp);
  return TakeoverStatus::Ok;
}

TakeoverStatus IntelDisplaySklTakeover::read(FirmwareState* out) {
  *out = FirmwareState();
  // 15.1: the firmware's power requests become the driver's, so nothing it left on goes off under the reads below.
  if (parts_.wells) parts_.wells->take_over_bios_requests();
  if (parts_.cdclk) {
    const CdclkStatus status = parts_.cdclk->read_out(&out->cdclk);
    if (status == CdclkStatus::DeviceNotAnswering) [[unlikely]] return TakeoverStatus::DeviceNotAnswering;
    out->cdclk_known = status == CdclkStatus::Ok;
  }
  out->dbuf_slices = parts_.dbuf.enabled_slices();
  for (uint8_t t = 0; t < kTakeoverTranscoders; ++t) {
    const TakeoverStatus status = read_transcoder(t, &out->transcoder[t]);
    if (status != TakeoverStatus::Ok) [[unlikely]] return status;
  }
  for (uint8_t p = 0; p < 4; ++p) {
    if (!info_.has_pipe(p)) continue;
    read_pipe(p, &out->pipe[p]);
  }
  for (uint8_t t = 0; t < kTakeoverTranscoders; ++t) {
    const FirmwareTranscoder& ft = out->transcoder[t];
    if (!ft.running || ft.pipe >= 4 || !info_.has_pipe(ft.pipe)) continue;
    FirmwarePipe& fp = out->pipe[ft.pipe];
    fp.active = true;
    fp.transcoder = t;
    const TakeoverStatus status = read_port(ft.function.port, out);
    if (status != TakeoverStatus::Ok) [[unlikely]] return status;
  }
  const TakeoverStatus dsi = read_dsi(&out->dsi);
  if (dsi != TakeoverStatus::Ok) [[unlikely]] return dsi;
  if (out->dsi.running && out->dsi.pipe < 4 && info_.has_pipe(out->dsi.pipe) && !out->pipe[out->dsi.pipe].active) {
    FirmwarePipe& fp = out->pipe[out->dsi.pipe];
    fp.active = true;
    fp.transcoder = uint8_t((out->dsi.ports & 1u) ? kTranscoderDsi0 : kTranscoderDsi1);
  }
  // The secondaries of a joined set run with their primary's transcoder.
  for (uint8_t p = 0; p < 4; ++p) {
    const FirmwarePipe& primary = out->pipe[p];
    if (!primary.active || primary.joined_pipes < 2) continue;
    for (uint8_t i = 1; i < primary.joined_pipes && p + i < 4; ++i) {
      out->pipe[p + i].active = true;
      out->pipe[p + i].transcoder = primary.transcoder;
    }
  }
  return TakeoverStatus::Ok;
}

TakeoverStatus IntelDisplaySklTakeover::keep(const FirmwareState& state) {
  if (!parts_.pll) return TakeoverStatus::Ok;
  // Two ports on one PLL must run its one state (TBT ports share the PLL at their own rates).
  for (uint32_t i = 0; i < state.ports && i < kPortCount; ++i) {
    for (uint32_t k = 0; k < i; ++k) {
      const FirmwarePort& a = state.port[i];
      const FirmwarePort& b = state.port[k];
      if (a.pll >= 0 && a.pll == b.pll && a.state.kind != PllKind::Tbt && !a.state.same_as(b.state)) [[unlikely]] return TakeoverStatus::Conflict;
    }
  }
  for (uint32_t i = 0; i < state.ports && i < kPortCount; ++i) {
    const FirmwarePort& fp = state.port[i];
    if (fp.pll < 0) continue;
    if (parts_.pll->adopt(fp.port, uint32_t(fp.pll), fp.state) != PllStatus::Ok) [[unlikely]] {
      // Back out the bookkeeping of what this call adopted; the firmware's PLLs keep running.
      for (uint32_t k = 0; k < i; ++k) {
        if (state.port[k].pll >= 0) (void)parts_.pll->disown(state.port[k].port);
      }
      return TakeoverStatus::PllFailed;
    }
  }
  return TakeoverStatus::Ok;
}

bool IntelDisplaySklTakeover::modeset_config(const FirmwareState& state, uint8_t pipe, ModesetConfig* out) const {
  if (pipe >= 4 || !state.pipe[pipe].active) [[unlikely]] return false;
  const FirmwarePipe& fp = state.pipe[pipe];
  // A DSI pipe is stopped by the DSI unit's disable (12.15), not by the order of 12.1.3.
  if (fp.transcoder >= kTakeoverTranscoders) [[unlikely]] return false;
  if (fp.joiner == JoinerRole::UncompressedSecondary || fp.joiner == JoinerRole::BigSecondary || fp.joiner == JoinerRole::UltraSecondary) [[unlikely]] {
    return false;
  }
  const FirmwareTranscoder& ft = state.transcoder[fp.transcoder < kTakeoverTranscoders ? fp.transcoder : 0];
  ModesetConfig c;
  c.pipe = pipe;
  c.transcoder = fp.transcoder;
  c.joiner.pipes = fp.joined_pipes;
  c.joiner.uncompressed = fp.joiner == JoinerRole::UncompressedPrimary;
  c.joiner.ultra = fp.joiner == JoinerRole::UltraPrimary;
  c.src_width = fp.src_width;
  c.src_height = fp.src_height;
  c.dp = ft.function.dp();
  c.m_n = ft.m_n;
  *out = c;
  return true;
}

}  // namespace hardware::intel_display_skl
