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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"

namespace hardware::amd_atom {

namespace {

// The largest CRTC parameter structure is 24 bytes; extra zeroed dwords are harmless (8.7).
using Params = AtomParams<32>;

static_assert(legacy::ATOM_SCALER_DISABLE == 0 && legacy::ATOM_SCALER_CENTER == 1 && legacy::ATOM_SCALER_EXPANSION == 2);
static_assert(legacy::ATOM_DISABLE == 0 && legacy::ATOM_ENABLE == 1 && legacy::ATOM_INIT == 7);

AtomError run(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t index, Params& ps, AtomRun* out) {
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.command_table(index);
  if (!table.present()) [[unlikely]] return table.error;
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  const AtomRun result = interpreter.execute(index, ps.view());
  if (out) *out = result;
  return result.error;
}

// a - b + c as a u16 field: false when the result is negative or above 0xFFFF.
bool field(int64_t value, uint32_t* out) {
  if (value < 0 || value > 0xFFFF) [[unlikely]] return false;
  *out = static_cast<uint32_t>(value);
  return true;
}

uint16_t half_or_zero(int64_t value) { return value > 0 ? static_cast<uint16_t>(value / 2 > 0xFFFF ? 0xFFFF : value / 2) : 0; }

}  // namespace

uint16_t crtc_misc(const AtomCrtcTiming& t, bool replication) {
  uint32_t misc = 0;
  misc |= t.nvsync ? legacy::ATOM_VSYNC_POLARITY : 0;
  misc |= t.nhsync ? legacy::ATOM_HSYNC_POLARITY : 0;
  misc |= t.csync ? legacy::ATOM_COMPOSITESYNC : 0;
  misc |= t.interlace ? legacy::ATOM_INTERLACE : 0;
  misc |= t.doublescan ? legacy::ATOM_DOUBLE_CLOCK_MODE : 0;
  misc |= (replication && t.pixel_double) ? (legacy::ATOM_H_REPLICATIONBY2 | legacy::ATOM_V_REPLICATIONBY2) : 0;
  return static_cast<uint16_t>(misc);
}

AtomOverscan compute_overscan(AtomScaling scaling, const AtomCrtcTiming& source, const AtomCrtcTiming& target) {
  AtomOverscan o;
  switch (scaling) {
    case AtomScaling::Center:
      o.left = o.right = half_or_zero(int64_t{target.hdisplay} - source.hdisplay);
      o.top = o.bottom = half_or_zero(int64_t{target.vdisplay} - source.vdisplay);
      return o;
    case AtomScaling::Aspect: {
      if (source.hdisplay == 0 || source.vdisplay == 0) [[unlikely]] return o;
      const int64_t a1 = int64_t{source.vdisplay} * target.hdisplay;
      const int64_t a2 = int64_t{target.vdisplay} * source.hdisplay;
      if (a1 > a2) {
        o.left = o.right = half_or_zero(int64_t{target.hdisplay} - a2 / source.vdisplay);
      } else if (a2 > a1) {
        o.top = o.bottom = half_or_zero(int64_t{target.vdisplay} - a1 / source.hdisplay);
      }
      return o;
    }
    case AtomScaling::None:
    case AtomScaling::Full:
      o.left = o.right = source.h_border;
      o.top = o.bottom = source.v_border;
      return o;
  }
  return o;
}

AtomError set_crtc_overscan(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomOverscan& overscan, AtomRun* out) {
  namespace p = legacy::SET_CRTC_OVERSCAN_PARAMETERS;
  Params ps;
  ps.set(p::usOverscanRight, overscan.right);
  ps.set(p::usOverscanLeft, overscan.left);
  ps.set(p::usOverscanBottom, overscan.bottom);
  ps.set(p::usOverscanTop, overscan.top);
  ps.set(p::ucCRTC, crtc);
  return run(interpreter, image, command::kSetCRTC_OverScan, ps, out);
}

AtomError enable_scaler(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, AtomScaler mode, AtomRun* out) {
  namespace p = legacy::ENABLE_SCALER_PARAMETERS;
  Params ps;
  ps.set(p::ucScaler, crtc);
  ps.set(p::ucEnable, static_cast<uint8_t>(mode));
  return run(interpreter, image, command::kEnableScaler, ps, out);
}

AtomError lock_crtc_registers(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, bool lock, AtomRun* out) {
  namespace p = legacy::ENABLE_CRTC_PARAMETERS;
  Params ps;
  ps.set(p::ucCRTC, crtc);
  ps.set(p::ucEnable, lock ? legacy::ATOM_ENABLE : legacy::ATOM_DISABLE);
  return run(interpreter, image, command::kUpdateCRTC_DoubleBufferRegisters, ps, out);
}

AtomError enable_crtc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, bool enable, AtomRun* out) {
  namespace p = legacy::ENABLE_CRTC_PARAMETERS;
  Params ps;
  ps.set(p::ucCRTC, crtc);
  ps.set(p::ucEnable, enable ? legacy::ATOM_ENABLE : legacy::ATOM_DISABLE);
  return run(interpreter, image, command::kEnableCRTC, ps, out);
}

AtomError blank_crtc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, bool blank, AtomRun* out) {
  namespace p = legacy::BLANK_CRTC_PARAMETERS;
  Params ps;
  ps.set(p::ucCRTC, crtc);
  ps.set(p::ucBlanking, blank ? legacy::ATOM_BLANKING : legacy::ATOM_BLANKING_OFF);
  return run(interpreter, image, command::kBlankCRTC, ps, out);
}

AtomError display_power_gating(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t pipe, AtomPowerGate action, AtomRun* out) {
  namespace p = legacy::ENABLE_DISP_POWER_GATING_PARAMETERS_V2_1;
  Params ps;
  ps.set(p::ucDispPipeId, action == AtomPowerGate::Init ? 0 : pipe);
  ps.set(p::ucEnable, static_cast<uint8_t>(action));
  return run(interpreter, image, command::kEnableDispPowerGating, ps, out);
}

AtomError set_crtc_dtd_timing(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomCrtcTiming& t, AtomRun* out) {
  namespace p = legacy::SET_CRTC_USING_DTD_TIMING_PARAMETERS;
  uint32_t h_size = 0, h_blank = 0, h_off = 0, h_width = 0, v_size = 0, v_blank = 0, v_off = 0, v_width = 0;
  const int64_t hb = t.h_border, vb = t.v_border;
  if (!field(int64_t{t.hdisplay} - 2 * hb, &h_size) || !field(int64_t{t.hblank_end} - t.hdisplay + 2 * hb, &h_blank) ||
      !field(int64_t{t.hsync_start} - t.hdisplay + hb, &h_off) || !field(int64_t{t.hsync_end} - t.hsync_start, &h_width) ||
      !field(int64_t{t.vdisplay} - 2 * vb, &v_size) || !field(int64_t{t.vblank_end} - t.vdisplay + 2 * vb, &v_blank) ||
      !field(int64_t{t.vsync_start} - t.vdisplay + vb, &v_off) || !field(int64_t{t.vsync_end} - t.vsync_start, &v_width)) [[unlikely]] {
    return AtomError::BadArgument;
  }
  Params ps;
  ps.set(p::usH_Size, h_size);
  ps.set(p::usH_Blanking_Time, h_blank);
  ps.set(p::usV_Size, v_size);
  ps.set(p::usV_Blanking_Time, v_blank);
  ps.set(p::usH_SyncOffset, h_off);
  ps.set(p::usH_SyncWidth, h_width);
  ps.set(p::usV_SyncOffset, v_off);
  ps.set(p::usV_SyncWidth, v_width);
  ps.set(p::susModeMiscInfo, crtc_misc(t, false));
  ps.set(p::ucH_Border, t.h_border);
  ps.set(p::ucV_Border, t.v_border);
  ps.set(p::ucCRTC, crtc);
  return run(interpreter, image, command::kSetCRTC_UsingDTDTiming, ps, out);
}

AtomError set_crtc_timing(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomCrtcTiming& t, AtomRun* out) {
  namespace p = legacy::SET_CRTC_TIMING_PARAMETERS;
  uint32_t h_width = 0, v_width = 0;
  if (!field(int64_t{t.hsync_end} - t.hsync_start, &h_width) || !field(int64_t{t.vsync_end} - t.vsync_start, &v_width)) [[unlikely]] {
    return AtomError::BadArgument;
  }
  Params ps;
  ps.set(p::usH_Total, t.htotal);
  ps.set(p::usH_Disp, t.hdisplay);
  ps.set(p::usH_SyncStart, t.hsync_start);
  ps.set(p::usH_SyncWidth, h_width);
  ps.set(p::usV_Total, t.vtotal);
  ps.set(p::usV_Disp, t.vdisplay);
  ps.set(p::usV_SyncStart, t.vsync_start);
  ps.set(p::usV_SyncWidth, v_width);
  ps.set(p::susModeMiscInfo, crtc_misc(t, true));
  ps.set(p::ucCRTC, crtc);
  // The overscan bytes are the mode's borders.
  ps.set(p::ucOverscanRight, t.h_border);
  ps.set(p::ucOverscanLeft, t.h_border);
  ps.set(p::ucOverscanBottom, t.v_border);
  ps.set(p::ucOverscanTop, t.v_border);
  return run(interpreter, image, command::kSetCRTC_Timing, ps, out);
}

AtomError set_crtc_dtd_timing_dc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t crtc, const AtomCrtcTiming& t, AtomRun* out) {
  namespace p = fw::set_crtc_using_dtd_timing_parameters;
  uint32_t h_blank = 0, h_off = 0, h_width = 0, v_blank = 0, v_off = 0, v_width = 0;
  if (!field(int64_t{t.htotal} - t.hdisplay, &h_blank) || !field(int64_t{t.hsync_start} - t.hdisplay, &h_off) ||
      !field(int64_t{t.hsync_end} - t.hsync_start, &h_width) || !field(int64_t{t.vtotal} - t.vdisplay, &v_blank) ||
      !field(int64_t{t.vsync_start} - t.vdisplay + (t.interlace ? 1 : 0), &v_off) || !field(int64_t{t.vsync_end} - t.vsync_start, &v_width))
      [[unlikely]] {
    return AtomError::BadArgument;
  }
  uint32_t misc = 0;
  misc |= t.nhsync ? legacy::ATOM_HSYNC_POLARITY : 0;
  misc |= t.nvsync ? legacy::ATOM_VSYNC_POLARITY : 0;
  misc |= t.interlace ? legacy::ATOM_INTERLACE : 0;
  misc |= t.doublescan ? legacy::ATOM_DOUBLE_CLOCK_MODE : 0;   // 0x100: horizontal count by two
  Params ps;
  ps.set(p::h_size, t.hdisplay);
  ps.set(p::h_blanking_time, h_blank);
  ps.set(p::v_size, t.vdisplay);
  ps.set(p::v_blanking_time, v_blank);
  ps.set(p::h_syncoffset, h_off);
  ps.set(p::h_syncwidth, h_width);
  ps.set(p::v_syncoffset, v_off);
  ps.set(p::v_syncwidth, v_width);
  ps.set(p::modemiscinfo, misc);
  ps.set(p::crtc_id, crtc);
  return run(interpreter, image, command::ksetcrtc_usingdtdtiming, ps, out);
}

}  // namespace hardware::amd_atom
