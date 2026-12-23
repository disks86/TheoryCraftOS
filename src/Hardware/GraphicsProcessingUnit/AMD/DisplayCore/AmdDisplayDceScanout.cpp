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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDceScanout.hpp"

namespace hardware::amd_display {

namespace {

using Fd = AmdDisplayField;
using R = AmdDisplayReg;
using S = AmdDisplayStatus;

constexpr uint32_t kMaxDtdValue = 0xFFFF;   // the DTD table's fields are 16-bit
constexpr uint32_t kMaxCrtcs = 6;
constexpr uint64_t kSurfaceAlignMask = 0xFF;   // 9.2: 256-byte aligned surfaces

struct DepthFormat {
  uint8_t depth, format;
};
// 9.3: GRPH_DEPTH / GRPH_FORMAT, indexed by AmdDceGrphFormat.
constexpr DepthFormat kDepthFormat[] = {{0, 0}, {1, 0}, {1, 1}, {2, 0}, {2, 1}, {3, 0}, {3, 0}};
static_assert(sizeof(kDepthFormat) / sizeof(kDepthFormat[0]) == uint32_t(AmdDceGrphFormat::Argb16161616Float) + 1);

struct Crossbars {
  uint8_t red, green, blue, alpha;
};
// 9.3: GRPH_SWAP_CNTL crossbars, indexed by AmdDceComponentOrder.
constexpr Crossbars kCrossbars[] = {{0, 0, 0, 0}, {2, 0, 2, 0}, {3, 3, 3, 3}};
static_assert(sizeof(kCrossbars) / sizeof(kCrossbars[0]) == uint32_t(AmdDceComponentOrder::Rgba) + 1);

}  // namespace

AmdDisplayStatus amd_dce_dtd_timing(uint32_t crtc, const AmdDceTiming& t, AmdVbiosDtdTiming* out) {
  if (crtc >= kMaxCrtcs || t.h_total == 0 || t.v_total == 0 || t.h_active == 0 || t.v_active == 0) [[unlikely]] return S::BadArgument;
  if (t.h_total > kMaxDtdValue || t.v_total > kMaxDtdValue) [[unlikely]] return S::BadArgument;
  // Section 16: the vertical front porch is at least 1 line (2 when interlaced).
  const uint32_t v_fp_min = t.interlaced ? 2 : 1;
  const uint32_t v_front_porch = t.v_front_porch < v_fp_min ? v_fp_min : t.v_front_porch;
  // In 64 bits so no sum wraps; every part must fit the total, and the sync must fit the blank after the front porch.
  const uint64_t h_used = uint64_t(t.h_front_porch) + t.h_border_right + t.h_active + t.h_border_left;
  const uint64_t v_used = uint64_t(v_front_porch) + t.v_border_bottom + t.v_active + t.v_border_top;
  if (h_used > t.h_total || v_used > t.v_total) [[unlikely]] return S::BadArgument;
  if (t.h_total - h_used < t.h_sync_width || t.v_total - v_used < t.v_sync_width) [[unlikely]] return S::BadArgument;
  if (t.h_sync_width == 0 || t.v_sync_width == 0) [[unlikely]] return S::BadArgument;

  AmdVbiosDtdTiming d;
  d.crtc = uint8_t(crtc);
  d.h_total = t.h_total;
  d.h_addressable = t.h_active;
  d.h_sync_start = uint32_t(uint64_t(t.h_active) + t.h_border_right + t.h_front_porch);   // <= h_total, checked above
  d.h_sync_width = t.h_sync_width;
  d.v_total = t.v_total;
  d.v_addressable = t.v_active;
  d.v_sync_start = uint32_t(uint64_t(t.v_active) + t.v_border_bottom + v_front_porch);
  d.v_sync_width = t.v_sync_width;
  d.h_border_left = t.h_border_left;
  d.h_border_right = t.h_border_right;
  d.v_border_top = t.v_border_top;
  d.v_border_bottom = t.v_border_bottom;
  d.h_sync_negative = t.h_sync_negative;
  d.v_sync_negative = t.v_sync_negative;
  d.interlaced = t.interlaced;
  d.h_count_by_two = t.h_count_by_two;
  *out = d;
  return S::Ok;
}

bool AmdDisplayDceScanout::dce() const {
  return version_ != AmdDisplayVersion::Unknown && version_ != AmdDisplayVersion::Count && !amd_display_is_dcn(version_);
}

bool AmdDisplayDceScanout::fits_all(ArrayView<const AmdFieldValue> fields) const {
  bool ok = true;
  for (const AmdFieldValue& f : fields) ok = ok & amd_fits(map_, f.field, f.value);
  return ok;
}

AmdDisplayStatus AmdDisplayDceScanout::write_fields(AmdDisplayReg reg, uint32_t instance, ArrayView<const AmdFieldValue> fields) {
  // Read-modify-write of any number of fields of one register (AmdDisplayRegisterMap::update takes four at most).
  uint32_t value = 0;
  if (!map_.read(reg, instance, &value)) [[unlikely]] return S::MissingRegister;
  for (const AmdFieldValue& f : fields) {
    const driver::RegisterField place = map_.field(f.field);
    if (place.bits == 0 || kAmdDisplayFieldRegister[uint32_t(f.field)] != reg) [[unlikely]] return S::MissingRegister;
    value = (value & ~place.mask()) | place.place(f.value);
  }
  return map_.write(reg, instance, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayDceScanout::program_timing(IAmdDisplayDceCrtcVbios& vbios, uint32_t crtc, const AmdDceTiming& timing) {
  if (!dce()) [[unlikely]] return S::NotSupported;
  AmdVbiosDtdTiming dtd;
  const S status = amd_dce_dtd_timing(crtc, timing, &dtd);
  if (status != S::Ok) [[unlikely]] return status;
  if (!map_.has_field(Fd::CrtcCountControl_CrtcHorzCountBy2En) || !map_.has(R::CrtcCountControl, crtc)) [[unlikely]] return S::MissingRegister;
  if (!vbios.set_crtc_using_dtd_timing(dtd)) [[unlikely]] return S::Failed;
  return amd_update_field(map_, Fd::CrtcCountControl_CrtcHorzCountBy2En, crtc, timing.h_count_by_two ? 1 : 0);
}

AmdDisplayStatus AmdDisplayDceScanout::enable_crtc(IAmdDisplayDceCrtcVbios& vbios, uint32_t crtc, bool enable) {
  if (!dce()) [[unlikely]] return S::NotSupported;
  if (crtc >= kMaxCrtcs || !map_.has(R::CrtcControl, crtc)) [[unlikely]] return S::BadArgument;
  if (enable) {
    // Only two DCE companions list CRTC_MASTER_UPDATE_MODE/LOCK: the writes are skipped where the version has no such register.
    if (map_.has(R::CrtcMasterUpdateMode, crtc)) {
      const S status = amd_update_field(map_, Fd::CrtcMasterUpdateMode_MasterUpdateMode, crtc, 0);
      if (status != S::Ok) [[unlikely]] return status;
    }
    if (map_.has(R::CrtcMasterUpdateLock, crtc)) {
      const S status = amd_update_field(map_, Fd::CrtcMasterUpdateLock_MasterUpdateLock, crtc, 0);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  return vbios.enable_crtc(crtc, enable) ? S::Ok : S::Failed;
}

AmdDisplayStatus AmdDisplayDceScanout::check_address(AmdDisplayField high, uint64_t address) const {
  if ((address & kSurfaceAlignMask) != 0) [[unlikely]] return S::BadArgument;
  if (!amd_fits(map_, high, uint32_t(address >> 32)) || (address >> 32) > 0xFFFFFFFFull) [[unlikely]] return S::BadArgument;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDceScanout::write_address(uint32_t pipe, bool secondary, uint64_t address) {
  const R high_reg = secondary ? R::GrphSecondarySurfaceAddressHigh : R::GrphPrimarySurfaceAddressHigh;
  const R low_reg = secondary ? R::GrphSecondarySurfaceAddress : R::GrphPrimarySurfaceAddress;
  const AmdFieldValue low_fields[] = {
      {secondary ? Fd::GrphSecondarySurfaceAddress_GrphSecondarySurfaceAddress : Fd::GrphPrimarySurfaceAddress_GrphPrimarySurfaceAddress,
       uint32_t(address) >> 8},
      {secondary ? Fd::GrphSecondarySurfaceAddress_GrphSecondaryDfqEnable : Fd::GrphPrimarySurfaceAddress_GrphPrimaryDfqEnable, 0},
  };
  uint32_t low = 0;
  if (!map_.compose(low_reg, low_fields, 2, &low)) [[unlikely]] return S::MissingRegister;
  // 6: the high register first; the low write arms the update.
  if (!map_.write(high_reg, pipe, uint32_t(address >> 32)) || !map_.write(low_reg, pipe, low)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDceScanout::flip(uint32_t pipe, uint64_t primary, uint64_t secondary, bool immediate) {
  if (!dce()) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::GrphUpdate, pipe) || !map_.has(R::GrphPrimarySurfaceAddress, pipe) || !map_.has(R::GrphPrimarySurfaceAddressHigh, pipe) ||
      !map_.has_field(Fd::GrphUpdate_GrphUpdateLock) || !map_.has_field(Fd::GrphFlipControl_GrphSurfaceUpdateHRetraceEn)) [[unlikely]]
    return S::MissingRegister;
  S status = check_address(Fd::GrphPrimarySurfaceAddressHigh_GrphPrimarySurfaceAddressHigh, primary);
  if (status != S::Ok) [[unlikely]] return status;
  if (secondary != 0) {
    if (!map_.has(R::GrphSecondarySurfaceAddress, pipe) || !map_.has(R::GrphSecondarySurfaceAddressHigh, pipe)) [[unlikely]]
      return S::MissingRegister;
    status = check_address(Fd::GrphSecondarySurfaceAddressHigh_GrphSecondarySurfaceAddressHigh, secondary);
    if (status != S::Ok) [[unlikely]] return status;
  }

  status = amd_update_field(map_, Fd::GrphUpdate_GrphUpdateLock, pipe, 1);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(map_, Fd::GrphFlipControl_GrphSurfaceUpdateHRetraceEn, pipe, immediate ? 1 : 0);
  if (status == S::Ok) status = write_address(pipe, false, primary);
  if (status == S::Ok && secondary != 0) status = write_address(pipe, true, secondary);
  // The lock is released whatever happened above, so the surface never stays locked.
  const S unlock = amd_update_field(map_, Fd::GrphUpdate_GrphUpdateLock, pipe, 0);
  return status != S::Ok ? status : unlock;
}

AmdDisplayStatus AmdDisplayDceScanout::flip_pending(uint32_t pipe, bool* pending) {
  if (!dce()) [[unlikely]] return S::NotSupported;
  uint32_t value = 0;
  if (!map_.has(R::GrphUpdate, pipe) || !map_.read_field(Fd::GrphUpdate_GrphSurfaceUpdatePending, pipe, &value)) [[unlikely]]
    return S::MissingRegister;
  *pending = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDceScanout::disable_surface(uint32_t pipe) {
  if (!dce()) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::GrphEnable, pipe)) [[unlikely]] return S::MissingRegister;
  return amd_update_field(map_, Fd::GrphEnable_GrphEnable, pipe, 0);
}

AmdDisplayStatus AmdDisplayDceScanout::program_surface(uint32_t pipe, const AmdDceSurface& s) {
  if (!dce()) [[unlikely]] return S::NotSupported;
  const R regs[] = {R::GrphEnable, R::GrphControl, R::GrphSwapCntl, R::PrescaleGrphControl, R::GrphXStart, R::GrphYStart,
                    R::GrphXEnd,   R::GrphYEnd,    R::GrphPitch,    R::GrphUpdate,          R::GrphFlipControl,
                    R::GrphPrimarySurfaceAddress, R::GrphPrimarySurfaceAddressHigh};
  for (const R reg : regs)
    if (!map_.has(reg, pipe)) [[unlikely]] return S::MissingRegister;
  if (uint32_t(s.format) > uint32_t(AmdDceGrphFormat::Argb16161616Float) || uint32_t(s.order) > uint32_t(AmdDceComponentOrder::Rgba) ||
      uint32_t(s.rotation) > uint32_t(AmdDceRotation::Rotate270)) [[unlikely]]
    return S::BadArgument;
  if (s.width == 0 || s.height == 0 || s.pitch_pixels < s.width) [[unlikely]] return S::BadArgument;
  // The DCE 6 companion lists no HW_ROTATION: only an unrotated surface is accepted there (nothing to write).
  const bool has_rotation = map_.has(R::HwRotation, pipe);
  if (!has_rotation && s.rotation != AmdDceRotation::None) [[unlikely]] return S::BadArgument;
  // RGBA is a 32-bit 8888 order; a palette has no component order.
  if ((s.order == AmdDceComponentOrder::Rgba && s.format != AmdDceGrphFormat::Argb8888) ||
      (s.format == AmdDceGrphFormat::Palette8 && s.order != AmdDceComponentOrder::Argb)) [[unlikely]]
    return S::BadArgument;
  // Each generation takes its own tiling form; the other form's values must be 0.
  const AmdDceTiling& t = s.tiling;
  const bool gfx6_set = (t.array_mode | t.bank_width | t.bank_height | t.macro_tile_aspect | t.tile_split | t.pipe_config | t.micro_tile_mode) != 0;
  const bool gfx9_set = (t.sw_mode | t.num_shader_engines | t.num_pipes) != 0 || t.se_enable;
  if (dce12() ? gfx6_set : gfx9_set) [[unlikely]] return S::BadArgument;
  const S address_ok = check_address(Fd::GrphPrimarySurfaceAddressHigh_GrphPrimarySurfaceAddressHigh, s.address);
  if (address_ok != S::Ok) [[unlikely]] return address_ok;

  const DepthFormat df = kDepthFormat[uint32_t(s.format)];
  AmdFieldValue control[12];
  uint32_t n = 0;
  control[n++] = {Fd::GrphControl_GrphDepth, df.depth};
  control[n++] = {Fd::GrphControl_GrphFormat, df.format};
  control[n++] = {Fd::GrphControl_GrphNumBanks, t.num_banks};
  control[n++] = {Fd::GrphControl_GrphColorExpansionMode, 1};
  control[n++] = {Fd::GrphControl_GrphZ, 0};
  if (dce12()) {
    control[n++] = {Fd::GrphControl_GrphSwMode, t.sw_mode};
    control[n++] = {Fd::GrphControl_GrphNumShaderEngines, t.num_shader_engines};
    control[n++] = {Fd::GrphControl_GrphNumPipes, t.num_pipes};
    control[n++] = {Fd::GrphControl_GrphSeEnable, t.se_enable ? 1u : 0u};
  } else {
    control[n++] = {Fd::GrphControl_GrphArrayMode, t.array_mode};
    control[n++] = {Fd::GrphControl_GrphBankWidth, t.bank_width};
    control[n++] = {Fd::GrphControl_GrphBankHeight, t.bank_height};
    control[n++] = {Fd::GrphControl_GrphMacroTileAspect, t.macro_tile_aspect};
    control[n++] = {Fd::GrphControl_GrphTileSplit, t.tile_split};
    control[n++] = {Fd::GrphControl_GrphPipeConfig, t.pipe_config};
    // GRPH_MICRO_TILE_MODE exists from DCE 8: on DCE 6 only 0 is accepted (and nothing is written).
    if (map_.has_field(Fd::GrphControl_GrphMicroTileMode)) {
      control[n++] = {Fd::GrphControl_GrphMicroTileMode, t.micro_tile_mode};
    } else if (t.micro_tile_mode != 0) [[unlikely]] {
      return S::BadArgument;
    }
  }
  const ArrayView<const AmdFieldValue> control_view(control, n);

  const Crossbars xb = kCrossbars[uint32_t(s.order)];
  const AmdFieldValue swap[] = {{Fd::GrphSwapCntl_GrphRedCrossbar, xb.red}, {Fd::GrphSwapCntl_GrphGreenCrossbar, xb.green},
                                {Fd::GrphSwapCntl_GrphBlueCrossbar, xb.blue}, {Fd::GrphSwapCntl_GrphAlphaCrossbar, xb.alpha}};
  const uint32_t fp = s.format == AmdDceGrphFormat::Argb16161616Float ? 1 : 0;
  const AmdFieldValue prescale[] = {{Fd::PrescaleGrphControl_GrphPrescaleSelect, fp}, {Fd::PrescaleGrphControl_GrphPrescaleRSign, fp},
                                    {Fd::PrescaleGrphControl_GrphPrescaleGSign, fp}, {Fd::PrescaleGrphControl_GrphPrescaleBSign, fp}};
  const bool swapped = s.rotation == AmdDceRotation::Rotate90 || s.rotation == AmdDceRotation::Rotate270;
  const AmdFieldValue geometry[] = {
      {Fd::GrphXStart_GrphXStart, 0},
      {Fd::GrphYStart_GrphYStart, 0},
      {Fd::GrphXEnd_GrphXEnd, swapped ? s.height : s.width},
      {Fd::GrphYEnd_GrphYEnd, swapped ? s.width : s.height},
      {Fd::GrphPitch_GrphPitch, s.pitch_pixels},
      {Fd::HwRotation_GrphRotationAngle, uint32_t(s.rotation)},   // the last entry: left out where the register does not exist
  };
  const ArrayView<const AmdFieldValue> geometry_view(geometry, has_rotation ? 6 : 5);
  // Every value against its field before the first write.
  if (!fits_all(control_view) || !fits_all(ArrayView<const AmdFieldValue>(swap)) || !fits_all(ArrayView<const AmdFieldValue>(prescale)) ||
      !fits_all(geometry_view)) [[unlikely]]
    return S::BadArgument;

  S status = amd_update_field(map_, Fd::GrphEnable_GrphEnable, pipe, 1);
  if (status == S::Ok) status = write_fields(R::GrphControl, pipe, control_view);
  if (status == S::Ok) status = write_fields(R::GrphSwapCntl, pipe, ArrayView<const AmdFieldValue>(swap));
  if (status == S::Ok) status = write_fields(R::PrescaleGrphControl, pipe, ArrayView<const AmdFieldValue>(prescale));
  for (const AmdFieldValue& g : geometry_view) {
    if (status != S::Ok) [[unlikely]] break;
    status = amd_update_field(map_, g.field, pipe, g.value);
  }
  if (status != S::Ok) [[unlikely]] {
    (void)disable_surface(pipe);   // a half-programmed surface is not left scanning out; the first failure is reported
    return status;
  }
  return flip(pipe, s.address, 0, false);
}

}  // namespace hardware::amd_display
