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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"

namespace hardware::amd_radeon {

namespace {
// The VGA control register of each CRTC (12.6 table).
constexpr uint32_t kVgaControl[6] = {0x0330, 0x0338, 0x03e0, 0x03e4, 0x03e8, 0x03ec};

// The first failure of a sequence that runs every step.
void keep_first(AtomCall* first, AtomCall result) {
  if (*first == AtomCall::Ok && result != AtomCall::Ok && result != AtomCall::NotApplicable) *first = result;
}
}  // namespace

uint16_t atom_mode_misc(const AtomCrtcTiming& t) {
  uint32_t misc = 0;
  misc |= t.nvsync ? atom::def::kAtomVsyncPolarity : 0;
  misc |= t.nhsync ? atom::def::kAtomHsyncPolarity : 0;
  misc |= t.csync ? atom::def::kAtomCompositesync : 0;
  misc |= t.interlace ? atom::def::kAtomInterlace : 0;
  misc |= t.double_clock ? atom::def::kAtomDoubleClockMode : 0;
  misc |= t.double_scan ? atom::def::kAtomHReplicationby2 | atom::def::kAtomVReplicationby2 : 0;
  return static_cast<uint16_t>(misc);
}

bool atom_overscan(RmxType rmx, uint32_t mode_h, uint32_t mode_v, uint32_t adj_h, uint32_t adj_v, uint32_t hborder, uint32_t vborder,
                   AtomOverscan* out) {
  AtomOverscan o;
  switch (rmx) {
    case RmxType::Centre:
      if (mode_h > adj_h || mode_v > adj_v) [[unlikely]] return false;
      o.left = o.right = (adj_h - mode_h) / 2;
      o.top = o.bottom = (adj_v - mode_v) / 2;
      break;
    case RmxType::Aspect: {
      if (mode_h == 0 || mode_v == 0 || mode_h > adj_h || mode_v > adj_v) [[unlikely]] return false;
      const uint64_t a1 = uint64_t{mode_v} * adj_h;   // the mode's height scaled by the panel's width
      const uint64_t a2 = uint64_t{adj_v} * mode_h;   // the panel's height scaled by the mode's width
      if (a1 > a2) {
        // The mode is taller than the panel: black bars left and right.
        o.left = o.right = static_cast<uint32_t>((adj_h - a2 / mode_v) / 2);
      } else if (a2 > a1) {
        o.top = o.bottom = static_cast<uint32_t>((adj_v - a1 / mode_h) / 2);
      }
      break;
    }
    case RmxType::Full:
    case RmxType::Off:
      o.left = o.right = hborder;
      o.top = o.bottom = vborder;
      break;
  }
  *out = o;
  return true;
}

uint32_t AmdRadeonAtomCrtc::crtc_count() const {
  const uint32_t n = chip_.crtc_count();
  return n < 6 ? n : 6;
}

AtomCall AmdRadeonAtomCrtc::crtc_enable_form(uint32_t table, uint32_t crtc, uint32_t value) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  using P = atom::ps::EnableCrtcParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcCRTC, crtc);
  args.put8(P::kUcEnable, value);
  return runner_.run(table, args);
}

AtomCall AmdRadeonAtomCrtc::enable_crtc(uint32_t crtc, bool enable) {
  return crtc_enable_form(atom::cmd::kEnableCRTC, crtc, enable ? atom::def::kAtomEnable : atom::def::kAtomDisable);
}

AtomCall AmdRadeonAtomCrtc::enable_mem_req(uint32_t crtc, bool enable) {
  if (!chip_.dce3() || chip_.dce6()) return AtomCall::NotApplicable;
  return crtc_enable_form(atom::cmd::kEnableCRTCMemReq, crtc, enable ? atom::def::kAtomEnable : atom::def::kAtomDisable);
}

AtomCall AmdRadeonAtomCrtc::lock(uint32_t crtc, bool lock) {
  return crtc_enable_form(atom::cmd::kUpdateCRTCDoubleBufferRegisters, crtc, lock ? atom::def::kAtomEnable : atom::def::kAtomDisable);
}

AtomCall AmdRadeonAtomCrtc::blank(uint32_t crtc, bool blank) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  using P = atom::ps::BlankCrtcParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcCRTC, crtc);
  args.put8(P::kUcBlanking, blank ? atom::def::kAtomBlanking : atom::def::kAtomBlankingOff);
  // DCE8: the table needs the CRTC's VGA mode bit while it runs; what was there is put back afterwards.
  const bool vga_bit = chip_.dce8();
  uint32_t saved = 0;
  if (vga_bit) {
    saved = access_.read(kVgaControl[crtc]);
    access_.write(kVgaControl[crtc], saved | 1u);
  }
  const AtomCall result = runner_.run(atom::cmd::kBlankCRTC, args);
  if (vga_bit) access_.write(kVgaControl[crtc], saved);
  return result;
}

AtomCall AmdRadeonAtomCrtc::power_gate(uint32_t crtc, bool gate) {
  if (!chip_.dce6()) return AtomCall::NotApplicable;
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  using P = atom::ps::EnableDispPowerGatingParametersV21;
  AtomArgs args(P::kSize);
  args.put8(P::kUcDispPipeId, crtc);
  args.put8(P::kUcEnable, gate ? atom::def::kAtomEnable : atom::def::kAtomDisable);
  return runner_.run(atom::cmd::kEnableDispPowerGating, args);
}

AtomCall AmdRadeonAtomCrtc::set_dtd_timing(uint32_t crtc, const AtomCrtcTiming& t, uint32_t hborder, uint32_t vborder) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  // The borders are inside the active area; the sync and blanking positions must follow the active area.
  const uint64_t h2 = uint64_t{hborder} * 2, v2 = uint64_t{vborder} * 2;
  if (h2 > t.hdisplay || v2 > t.vdisplay || t.hblank_end < t.hdisplay || t.vblank_end < t.vdisplay || t.hsync_start < t.hdisplay ||
      t.vsync_start < t.vdisplay || t.hsync_end < t.hsync_start || t.vsync_end < t.vsync_start) [[unlikely]]
    return AtomCall::BadArgument;
  using P = atom::ps::SetCrtcUsingDtdTimingParameters;
  AtomArgs args(P::kSize);
  args.put16(P::kUsH_Size, static_cast<uint32_t>(t.hdisplay - h2));
  args.put16(P::kUsH_Blanking_Time, static_cast<uint32_t>(t.hblank_end - t.hdisplay + h2));
  args.put16(P::kUsV_Size, static_cast<uint32_t>(t.vdisplay - v2));
  args.put16(P::kUsV_Blanking_Time, static_cast<uint32_t>(t.vblank_end - t.vdisplay + v2));
  args.put16(P::kUsH_SyncOffset, t.hsync_start - t.hdisplay + hborder);
  args.put16(P::kUsH_SyncWidth, t.hsync_end - t.hsync_start);
  args.put16(P::kUsV_SyncOffset, t.vsync_start - t.vdisplay + vborder);
  args.put16(P::kUsV_SyncWidth, t.vsync_end - t.vsync_start);
  args.put16(P::kSusModeMiscInfo, atom_mode_misc(t));
  args.put8(P::kUcH_Border, hborder);
  args.put8(P::kUcV_Border, vborder);
  args.put8(P::kUcCRTC, crtc);
  return runner_.run(atom::cmd::kSetCRTCUsingDTDTiming, args);
}

AtomCall AmdRadeonAtomCrtc::set_timing(uint32_t crtc, const AtomCrtcTiming& t, uint32_t hborder, uint32_t vborder) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  if (t.hsync_end < t.hsync_start || t.vsync_end < t.vsync_start) [[unlikely]] return AtomCall::BadArgument;
  using P = atom::ps::SetCrtcTimingParameters;
  AtomArgs args(P::kSize);
  args.put16(P::kUsH_Total, t.htotal);
  args.put16(P::kUsH_Disp, t.hdisplay);
  args.put16(P::kUsH_SyncStart, t.hsync_start);
  args.put16(P::kUsH_SyncWidth, t.hsync_end - t.hsync_start);
  args.put16(P::kUsV_Total, t.vtotal);
  args.put16(P::kUsV_Disp, t.vdisplay);
  args.put16(P::kUsV_SyncStart, t.vsync_start);
  args.put16(P::kUsV_SyncWidth, t.vsync_end - t.vsync_start);
  args.put16(P::kSusModeMiscInfo, atom_mode_misc(t));
  args.put8(P::kUcCRTC, crtc);
  args.put8(P::kUcOverscanRight, hborder);
  args.put8(P::kUcOverscanLeft, hborder);
  args.put8(P::kUcOverscanBottom, vborder);
  args.put8(P::kUcOverscanTop, vborder);
  return runner_.run(atom::cmd::kSetCRTCTiming, args);
}

AtomCall AmdRadeonAtomCrtc::set_overscan(uint32_t crtc, const AtomOverscan& o) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  using P = atom::ps::SetCrtcOverscanParameters;
  AtomArgs args(P::kSize);
  args.put16(P::kUsOverscanRight, o.right);
  args.put16(P::kUsOverscanLeft, o.left);
  args.put16(P::kUsOverscanBottom, o.bottom);
  args.put16(P::kUsOverscanTop, o.top);
  args.put8(P::kUcCRTC, crtc);
  return runner_.run(atom::cmd::kSetCRTCOverScan, args);
}

AtomCall AmdRadeonAtomCrtc::enable_scaler(uint32_t crtc, ScalerMode mode, uint8_t tv_standard) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  if (!chip_.avivo() && crtc != 0) return AtomCall::NotApplicable;
  using P = atom::ps::EnableScalerParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcScaler, crtc);
  // The r4xx ATOM path has no "disabled" scaler: an unscaled mode is centred there.
  const ScalerMode sent = (!chip_.avivo() && mode == ScalerMode::Disable) ? ScalerMode::Centre : mode;
  args.put8(P::kUcEnable, static_cast<uint32_t>(sent));
  if (mode == ScalerMode::MultiTap) args.put8(P::kUcTVStandard, tv_standard);
  return runner_.run(atom::cmd::kEnableScaler, args);
}

AtomCall AmdRadeonAtomCrtc::select_source(uint32_t crtc, const AtomCrtcSource& s) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  AtomRevision rev;
  const AtomCall found = atom_revision(runner_, atom::cmd::kSelectCRTCSource, &rev);
  if (found != AtomCall::Ok) [[unlikely]] return found;
  if (rev.frev != 1) [[unlikely]] return AtomCall::UnknownRevision;
  switch (rev.crev) {
    case 1: {
      using P = atom::ps::SelectCrtcSourceParameters;
      AtomArgs args(P::kSize);
      args.put8(P::kUcCRTC, s.legacy_crtc_shift ? crtc << 2 : crtc);
      args.put8(P::kUcDevice, s.device_index);
      return runner_.run(atom::cmd::kSelectCRTCSource, args);
    }
    case 2: {
      using P = atom::ps::SelectCrtcSourceParametersV2;
      AtomArgs args(P::kSize);
      args.put8(P::kUcCRTC, crtc);
      args.put8(P::kUcEncoderID, s.encoder_id);
      args.put8(P::kUcEncodeMode, s.encoder_mode);
      return runner_.run(atom::cmd::kSelectCRTCSource, args);
    }
    case 3: {
      using P = atom::ps::SelectCrtcSourceParametersV3;
      AtomArgs args(P::kSize);
      args.put8(P::kUcCRTC, crtc);
      args.put8(P::kUcEncoderID, s.encoder_id);
      args.put8(P::kUcEncodeMode, s.encoder_mode);
      args.put8(P::kUcDstBpc, s.dst_bpc);
      return runner_.run(atom::cmd::kSelectCRTCSource, args);
    }
    default: return AtomCall::UnknownRevision;
  }
}

AtomCall AmdRadeonAtomCrtc::enable_yuv(uint32_t crtc, bool enable) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  using P = atom::ps::EnableYuvParameters;
  AtomArgs args(P::kSize);
  args.put8(P::kUcEnable, enable ? atom::def::kAtomEnable : atom::def::kAtomDisable);
  args.put8(P::kUcCRTC, crtc);
  return runner_.run(atom::cmd::kEnableYUV, args);
}

AtomCall AmdRadeonAtomCrtc::dpms(uint32_t crtc, bool on, bool was_on) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  AtomCall first = AtomCall::Ok;
  if (on) {
    keep_first(&first, enable_crtc(crtc, true));
    keep_first(&first, enable_mem_req(crtc, true));
    keep_first(&first, blank(crtc, false));
  } else {
    if (was_on) keep_first(&first, blank(crtc, true));
    keep_first(&first, enable_mem_req(crtc, false));
    keep_first(&first, enable_crtc(crtc, false));
  }
  return first;
}

AtomCall AmdRadeonAtomCrtc::prepare(uint32_t crtc, bool was_on) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  AtomCall first = AtomCall::Ok;
  keep_first(&first, power_gate(crtc, false));
  keep_first(&first, lock(crtc, true));
  keep_first(&first, dpms(crtc, false, was_on));
  return first;
}

AtomCall AmdRadeonAtomCrtc::commit(uint32_t crtc) {
  if (!valid(crtc)) [[unlikely]] return AtomCall::BadArgument;
  AtomCall first = AtomCall::Ok;
  keep_first(&first, dpms(crtc, true, false));
  keep_first(&first, lock(crtc, false));
  return first;
}

AtomCall AmdRadeonAtomCrtc::set_mode_timing(uint32_t crtc, const AtomCrtcTiming& t, uint32_t hborder, uint32_t vborder, bool tv_or_cv) {
  if (chip_.dce4()) return set_dtd_timing(crtc, t, hborder, vborder);
  if (chip_.avivo()) return tv_or_cv ? set_timing(crtc, t, hborder, vborder) : set_dtd_timing(crtc, t, hborder, vborder);
  const AtomCall timing = set_timing(crtc, t, hborder, vborder);
  if (timing != AtomCall::Ok || crtc != 0) return timing;
  return set_dtd_timing(crtc, t, hborder, vborder);
}

AtomCall AmdRadeonAtomCrtc::set_scaling(uint32_t crtc, const AtomOverscan& overscan, ScalerMode mode, uint8_t tv_standard) {
  const AtomCall o = set_overscan(crtc, overscan);
  if (o != AtomCall::Ok) [[unlikely]] return o;
  const AtomCall s = enable_scaler(crtc, mode, tv_standard);
  return s == AtomCall::NotApplicable ? AtomCall::Ok : s;
}

}  // namespace hardware::amd_radeon
