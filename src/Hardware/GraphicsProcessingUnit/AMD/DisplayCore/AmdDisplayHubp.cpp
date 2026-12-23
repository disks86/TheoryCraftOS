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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubp.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;
using F = AmdDisplaySurfaceFormat;

// 5.2 SURFACE_PIXEL_FORMAT codes, crossbar order, plane layout and size. Indexed by AmdDisplaySurfaceFormat.
constexpr AmdDisplayFormatInfo kFormats[uint32_t(F::Count)] = {
    {1, false, false, false, false, 2},    // Argb1555
    {3, false, false, false, false, 2},    // Rgb565
    {8, false, false, false, false, 4},    // Argb8888
    {8, true, false, false, false, 4},     // Abgr8888
    {9, false, false, false, false, 4},    // Rgba8888
    {10, false, false, false, false, 4},   // Argb2101010
    {10, true, false, false, false, 4},    // Abgr2101010
    {10, true, false, false, false, 4},    // Abgr2101010XrBias
    {12, false, false, false, false, 4},   // Aycrcb8888
    {24, false, false, false, true, 8},    // Argb16161616Float
    {24, true, false, false, true, 8},     // Abgr16161616Float
    {26, false, false, false, false, 8},   // Argb16161616
    {26, true, false, false, false, 8},    // Abgr16161616
    {64, false, true, false, false, 1},    // Nv21
    {65, false, true, false, false, 1},    // Nv12
    {66, false, true, false, false, 2},    // P010CrCb
    {67, false, true, false, false, 2},    // P010
    {112, false, false, false, false, 4},  // Rgb111110Fixed
    {113, false, false, false, false, 4},  // Bgr101111Fixed
    {114, false, false, false, false, 4},  // Acrycb2101010
    {116, false, false, false, false, 4},  // Rgbe
    {116, false, false, true, false, 4},   // RgbeAlpha
    {118, false, false, false, false, 4},  // Rgb111110Float
    {119, false, false, false, false, 4},  // Bgr101111Float
};

constexpr uint32_t kCrossbarArgbCbB = 2, kCrossbarArgbCrR = 3;
constexpr uint64_t kSurfaceAlignment = 256;            // 9.2
constexpr uint64_t kBlankPollUs = 1, kBlankTimeoutDcn1Us = 200, kBlankTimeoutUs = 100'000;   // 7.2 step 8.4
constexpr uint32_t kCursorChunkHdlAdjust = 3;          // 5.2 CURSOR_SETTINGS
constexpr uint32_t kSystemAccessMode = 3;              // 9.1 DCN_VM_MX_L1_TLB_CNTL
constexpr uint32_t kMaxCursorSize = 256;
constexpr uint32_t kCursorMallBytes = 16 * 1024;       // 9.4

[[nodiscard]] bool cursor_pitch_code(uint32_t pitch, uint32_t* code) {
  // 64/128/256 pixels -> 0/1/2.
  *code = pitch == 128 ? 1u : pitch == 256 ? 2u : 0u;
  return pitch == 64 || pitch == 128 || pitch == 256;
}

}  // namespace

AmdDisplayFormatInfo amd_display_format_info(AmdDisplaySurfaceFormat format) {
  const uint32_t index = uint32_t(format);
  return index < uint32_t(F::Count) ? kFormats[index] : AmdDisplayFormatInfo{0, false, false, false, false, 0};
}

uint32_t amd_display_cursor_lines_per_chunk(const AmdDisplayCursor& cursor) {
  // 5.2: 16 lines for monochrome or up to 32 wide, 8 up to 64, 4 up to 128, else 2 (code = log2 lines).
  if (cursor.mode == AmdDisplayCursorMode::Monochrome) return 4;
  const uint32_t w = cursor.width;
  return w <= 32 ? 4u : w <= 64 ? 3u : w <= 128 ? 2u : 1u;
}

bool amd_display_cursor_uses_mall(const AmdDisplayCursor& cursor) {
  // 9.4: pitch x height bytes, halved for monochrome, x4 for 32-bit, x8 for the 64-bit cursors; cached above 16 KiB.
  const uint64_t pixels = uint64_t(cursor.pitch) * cursor.height;
  uint64_t bytes = pixels * 4;
  if (cursor.mode == AmdDisplayCursorMode::Monochrome) bytes = pixels / 2;
  if (cursor.mode == AmdDisplayCursorMode::Fp64Premultiplied || cursor.mode == AmdDisplayCursorMode::Fp64Unpremultiplied) bytes = pixels * 8;
  return bytes > kCursorMallBytes;
}

AmdDisplayStatus AmdDisplayHubp::set_clock(uint32_t pipe, bool on) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  return amd_update_field(registers_, Fd::HubpClkCntl_HubpClockEnable, pipe, on ? 1 : 0);
}

AmdDisplayStatus AmdDisplayHubp::plan_tiling(const AmdDisplayTiling& t, TilingPlan* plan) const {
  plan->addr_count = plan->tiling_count = 0;
  if (!amd_fits(registers_, Fd::DcsurfTilingConfig_SwMode, t.sw_mode)) [[unlikely]] return S::BadArgument;
  plan->tiling[plan->tiling_count++] = {Fd::DcsurfTilingConfig_SwMode, t.sw_mode};
  // DCN 4.x (GFX12 swizzle): SW_MODE only; DCSURF_ADDR_CONFIG exists but the hardware ignores it.
  if (uint8_t(group_) >= uint8_t(G::Dcn401)) return S::Ok;

  // DCN 1.0 to 3.x: every ADDR_CONFIG field the generation has (NUM_BANKS on DCN 1, NUM_SE/NUM_RB_PER_SE on DCN 1/2, NUM_PKRS on DCN 3).
  const AmdFieldValue addr[kTilingAddrFields] = {
      {Fd::DcsurfAddrConfig_NumPipes, t.num_pipes},           {Fd::DcsurfAddrConfig_NumBanks, t.num_banks},
      {Fd::DcsurfAddrConfig_PipeInterleave, t.pipe_interleave}, {Fd::DcsurfAddrConfig_NumSe, t.num_se},
      {Fd::DcsurfAddrConfig_NumRbPerSe, t.num_rb_per_se},     {Fd::DcsurfAddrConfig_MaxCompressedFrags, t.max_compressed_frags},
      {Fd::DcsurfAddrConfig_NumPkrs, t.num_pkrs},
  };
  const AmdFieldValue tiling[3] = {
      {Fd::DcsurfTilingConfig_MetaLinear, t.meta_linear ? 1u : 0u},
      {Fd::DcsurfTilingConfig_RbAligned, t.rb_aligned ? 1u : 0u},
      {Fd::DcsurfTilingConfig_PipeAligned, t.pipe_aligned ? 1u : 0u},
  };
  if (!registers_.has_field(Fd::DcsurfAddrConfig_NumPipes)) [[unlikely]] return S::MissingRegister;
  for (const AmdFieldValue& f : addr) {
    if (!registers_.has_field(f.field)) {
      if (f.value != 0) [[unlikely]] return S::NotSupported;   // a parameter this generation's address config does not take
      continue;
    }
    if (!amd_fits(registers_, f.field, f.value)) [[unlikely]] return S::BadArgument;
    plan->addr[plan->addr_count++] = f;
  }
  for (const AmdFieldValue& f : tiling) {
    if (!registers_.has_field(f.field)) {
      if (f.value != 0) [[unlikely]] return S::NotSupported;   // RB_ALIGNED is gone from DCN 3
      continue;
    }
    plan->tiling[plan->tiling_count++] = f;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubp::write_tiling(uint32_t pipe, const TilingPlan& plan) {
  if (plan.addr_count != 0) {
    uint32_t value = 0;
    if (!registers_.read(R::DcsurfAddrConfig, pipe, &value)) [[unlikely]] return S::MissingRegister;
    for (uint32_t i = 0; i < plan.addr_count; ++i) {
      const driver::RegisterField place = registers_.field(plan.addr[i].field);
      value = (value & ~place.mask()) | place.place(plan.addr[i].value);
    }
    if (!registers_.write(R::DcsurfAddrConfig, pipe, value)) [[unlikely]] return S::MissingRegister;
  }
  return registers_.update(R::DcsurfTilingConfig, pipe, plan.tiling, plan.tiling_count) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHubp::set_tiling(uint32_t pipe, const AmdDisplayTiling& t) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DcsurfTilingConfig, pipe)) [[unlikely]] return S::MissingRegister;
  TilingPlan plan;
  const S status = plan_tiling(t, &plan);
  if (status != S::Ok) [[unlikely]] return status;
  return write_tiling(pipe, plan);
}

AmdDisplayStatus amd_display_dcc_displayable(AmdDisplayVersion version, const AmdDisplaySurface& s) {
  if (!s.dcc.enable) return S::Ok;
  if (amd_display_format_info(s.format).bytes_per_pixel != 4) [[unlikely]] return S::NotSupported;
  const AmdDcnGroup group = amd_dcn_group(version);
  if (group == AmdDcnGroup::None) return S::Ok;   // DCE scans DCC out through the GRPH block, not here
  constexpr uint32_t kLargeSurface = 2560;
  const uint32_t width = s.dcc.surface_width != 0 ? s.dcc.surface_width : s.viewport.width;
  const uint32_t height = s.dcc.surface_height != 0 ? s.dcc.surface_height : s.viewport.height;
  // GFX9 parts: DCN 1.x and DCN 2.1 (Renoir). DCN 1/2 say "independent 64-byte blocks" with IND_64B_BLK; DCN 3+ with IND_BLK 1 or 3.
  const bool gfx9 = group == AmdDcnGroup::Dcn1 || version == AmdDisplayVersion::Dcn21;
  const bool dcn12 = group == AmdDcnGroup::Dcn1 || group == AmdDcnGroup::Dcn2;
  const bool independent_64b = dcn12 ? s.dcc.independent_64b : (s.dcc.ind_blk == 1) | (s.dcc.ind_blk == 3);
  const bool small_blocks = independent_64b & (s.dcc.max_compressed_block == 64);
  if ((gfx9 | (width > kLargeSurface) | (height > kLargeSurface)) & !small_blocks) [[unlikely]] return S::NotSupported;
  const bool navi1x = group == AmdDcnGroup::Dcn2 && !gfx9;
  if (navi1x && s.dcc.independent_128b) [[unlikely]] return S::NotSupported;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubp::program(uint32_t pipe, uint32_t otg, const AmdDisplaySurface& s) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const AmdDisplayFormatInfo info = amd_display_format_info(s.format);
  if (info.bytes_per_pixel == 0 || s.rotation > 3) [[unlikely]] return S::BadArgument;
  if (s.pitch == 0 || s.viewport.width == 0 || s.viewport.height == 0) [[unlikely]] return S::BadArgument;
  if (info.video && (s.pitch_c == 0 || s.viewport_c.width == 0 || s.viewport_c.height == 0)) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DchubpCntl, pipe)) [[unlikely]] return S::MissingRegister;
  if (info.alpha_plane && !registers_.has_field(Fd::DcsurfSurfaceConfig_AlphaPlaneEn)) [[unlikely]] return S::NotSupported;
  const bool dcn3 = amd_dcn_at_least_30(group_);
  if (!dcn3 && (s.dcc.ind_blk != 0 || s.dcc.ind_blk_c != 0)) [[unlikely]] return S::NotSupported;
  if (dcn3 && s.dcc.independent_64b) [[unlikely]] return S::NotSupported;
  if (s.dcc.ind_blk > 3 || s.dcc.ind_blk_c > 3) [[unlikely]] return S::BadArgument;
  if (amd_display_dcc_displayable(version_, s) != S::Ok) [[unlikely]] return S::NotSupported;
  TilingPlan tiling;
  S status = plan_tiling(s.tiling, &tiling);
  if (status != S::Ok) [[unlikely]] return status;

  // Step 2.
  if (!amd_fits(registers_, Fd::DchubpCntl_HubpVtgSel, otg)) [[unlikely]] return S::BadArgument;
  status = amd_update_field(registers_, Fd::DchubpCntl_HubpVtgSel, pipe, otg);
  if (status != S::Ok) [[unlikely]] return status;

  // Step 3: format and crossbar.
  status = amd_update(registers_, R::DcsurfSurfaceConfig, pipe,
                      {{Fd::DcsurfSurfaceConfig_SurfacePixelFormat, info.code},
                       {Fd::DcsurfSurfaceConfig_RotationAngle, s.rotation},
                       {Fd::DcsurfSurfaceConfig_HMirrorEn, s.h_mirror ? 1u : 0u}});
  if (status != S::Ok) [[unlikely]] return status;
  // ALPHA_PLANE_EN exists only where RGBE with a separate alpha plane does.
  if (registers_.has_field(Fd::DcsurfSurfaceConfig_AlphaPlaneEn)) {
    status = amd_update_field(registers_, Fd::DcsurfSurfaceConfig_AlphaPlaneEn, pipe, info.alpha_plane ? 1 : 0);
    if (status != S::Ok) [[unlikely]] return status;
  } else if (info.alpha_plane) [[unlikely]] {
    return S::NotSupported;
  }
  const uint32_t cb_b = info.abgr ? kCrossbarArgbCrR : kCrossbarArgbCbB;
  const uint32_t cr_r = info.abgr ? kCrossbarArgbCbB : kCrossbarArgbCrR;
  status = amd_update(registers_, R::HubpretControl, pipe, {{Fd::HubpretControl_CrossbarSrcCbB, cb_b}, {Fd::HubpretControl_CrossbarSrcCrR, cr_r}});
  if (status != S::Ok) [[unlikely]] return status;

  // Tiling (9.3).
  status = write_tiling(pipe, tiling);
  if (status != S::Ok) [[unlikely]] return status;

  // DCC (9.3, 5.2): IND_64B_BLK on DCN 1/2, IND_BLK(_C) on DCN 3+.
  if (s.dcc.enable && !registers_.has_field(Fd::DcsurfSurfaceControl_PrimarySurfaceDccEn)) [[unlikely]] return S::MissingRegister;
  if (dcn3) {
    status = amd_update(registers_, R::DcsurfSurfaceControl, pipe,
                        {{Fd::DcsurfSurfaceControl_PrimarySurfaceDccEn, s.dcc.enable ? 1u : 0u},
                         {Fd::DcsurfSurfaceControl_PrimarySurfaceDccIndBlk, s.dcc.ind_blk},
                         {Fd::DcsurfSurfaceControl_PrimarySurfaceDccIndBlkC, s.dcc.ind_blk_c}});
  } else {
    status = amd_update(registers_, R::DcsurfSurfaceControl, pipe,
                        {{Fd::DcsurfSurfaceControl_PrimarySurfaceDccEn, s.dcc.enable ? 1u : 0u},
                         {Fd::DcsurfSurfaceControl_PrimarySurfaceDccInd64bBlk, s.dcc.independent_64b ? 1u : 0u}});
  }
  if (status != S::Ok) [[unlikely]] return status;

  // Pitch - 1 (meta pitch - 1; 0 when there is no meta surface).
  const uint32_t meta = s.meta_pitch == 0 ? 0 : s.meta_pitch - 1;
  if (!amd_fits(registers_, Fd::DcsurfSurfacePitch_Pitch, s.pitch - 1) || !amd_fits(registers_, Fd::DcsurfSurfacePitch_MetaPitch, meta)) [[unlikely]] {
    return S::BadArgument;
  }
  status = amd_update(registers_, R::DcsurfSurfacePitch, pipe, {{Fd::DcsurfSurfacePitch_Pitch, s.pitch - 1}, {Fd::DcsurfSurfacePitch_MetaPitch, meta}});
  if (status != S::Ok) [[unlikely]] return status;

  // Viewport (luma), and chroma for the two-plane formats.
  const AmdDisplayField vp[4] = {Fd::DcsurfPriViewportStart_PriViewportXStart, Fd::DcsurfPriViewportStart_PriViewportYStart,
                                 Fd::DcsurfPriViewportDimension_PriViewportWidth, Fd::DcsurfPriViewportDimension_PriViewportHeight};
  const uint32_t vpv[4] = {s.viewport.x, s.viewport.y, s.viewport.width, s.viewport.height};
  for (uint32_t i = 0; i < 4; ++i) {
    if (!amd_fits(registers_, vp[i], vpv[i])) [[unlikely]] return S::BadArgument;
  }
  status = amd_update(registers_, R::DcsurfPriViewportStart, pipe, {{vp[0], vpv[0]}, {vp[1], vpv[1]}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::DcsurfPriViewportDimension, pipe, {{vp[2], vpv[2]}, {vp[3], vpv[3]}});
  if (status != S::Ok) [[unlikely]] return status;
  if (info.video) {
    const uint32_t meta_c = s.meta_pitch_c == 0 ? 0 : s.meta_pitch_c - 1;
    const AmdDisplayField vc[4] = {Fd::DcsurfPriViewportStartC_PriViewportXStartC, Fd::DcsurfPriViewportStartC_PriViewportYStartC,
                                   Fd::DcsurfPriViewportDimensionC_PriViewportWidthC, Fd::DcsurfPriViewportDimensionC_PriViewportHeightC};
    const uint32_t vcv[4] = {s.viewport_c.x, s.viewport_c.y, s.viewport_c.width, s.viewport_c.height};
    for (uint32_t i = 0; i < 4; ++i) {
      if (!amd_fits(registers_, vc[i], vcv[i])) [[unlikely]] return S::BadArgument;
    }
    if (!amd_fits(registers_, Fd::DcsurfSurfacePitchC_PitchC, s.pitch_c - 1) || !amd_fits(registers_, Fd::DcsurfSurfacePitchC_MetaPitchC, meta_c)) [[unlikely]] {
      return S::BadArgument;
    }
    status = amd_update(registers_, R::DcsurfSurfacePitchC, pipe, {{Fd::DcsurfSurfacePitchC_PitchC, s.pitch_c - 1}, {Fd::DcsurfSurfacePitchC_MetaPitchC, meta_c}});
    if (status != S::Ok) [[unlikely]] return status;
    status = amd_update(registers_, R::DcsurfPriViewportStartC, pipe, {{vc[0], vcv[0]}, {vc[1], vcv[1]}});
    if (status != S::Ok) [[unlikely]] return status;
    status = amd_update(registers_, R::DcsurfPriViewportDimensionC, pipe, {{vc[2], vcv[2]}, {vc[3], vcv[3]}});
    if (status != S::Ok) [[unlikely]] return status;
  }

  // Step 4 VM: VMID on DCN 2+ (DCN 1.0 has none: set_vm_dcn1()).
  if (group_ == G::Dcn1) {
    if (s.vmid != 0) [[unlikely]] return S::NotSupported;
    return S::Ok;
  }
  if (!amd_fits(registers_, Fd::VmidSettings0_Vmid, s.vmid)) [[unlikely]] return S::BadArgument;
  return amd_update_field(registers_, Fd::VmidSettings0_Vmid, pipe, s.vmid);
}

AmdDisplayStatus AmdDisplayHubp::write_pages(AmdDisplayReg msb, AmdDisplayField msb_field, AmdDisplayReg lsb, uint32_t pipe, uint64_t page,
                                             const AmdFieldValue* extra) {
  if (!amd_fits(registers_, msb_field, uint32_t(page >> 32)) || (page >> 32) > 0xFFFF'FFFFull) [[unlikely]] return S::BadArgument;
  AmdFieldValue fields[2] = {{msb_field, uint32_t(page >> 32)}, {}};
  const uint32_t count = extra != nullptr ? 2u : 1u;
  if (extra != nullptr) fields[1] = *extra;
  if (!registers_.update(msb, pipe, fields, count)) [[unlikely]] return S::MissingRegister;
  return registers_.write(lsb, pipe, uint32_t(page)) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHubp::set_vm_dcn1(uint32_t pipe, const AmdDisplayHubpVm& vm) {
  if (group_ != G::Dcn1) [[unlikely]] return S::NotSupported;
  const AmdFieldValue default_system{Fd::HubpVmSystemApertureDefaultAddrMsb_McVmSystemApertureDefaultSystem, vm.aperture_default_system ? 1u : 0u};
  const AmdFieldValue fault_system{Fd::HubpVmContext0FaultDefaultAddrMsb_VmContext0ProtectionFaultDefaultSystem, vm.context0_fault_system ? 1u : 0u};
  struct Pair {
    R msb;
    Fd field;
    R lsb;
    uint64_t page;
    const AmdFieldValue* extra;
  };
  const Pair pairs[] = {
      {R::HubpVmSystemApertureDefaultAddrMsb, Fd::HubpVmSystemApertureDefaultAddrMsb_McVmSystemApertureDefaultAddrMsb,
       R::HubpVmSystemApertureDefaultAddrLsb, vm.aperture_default, &default_system},
      {R::HubpVmSystemApertureLowAddrMsb, Fd::HubpVmSystemApertureLowAddrMsb_McVmSystemApertureLowAddrMsb,
       R::HubpVmSystemApertureLowAddrLsb, vm.aperture_low, nullptr},
      {R::HubpVmSystemApertureHighAddrMsb, Fd::HubpVmSystemApertureHighAddrMsb_McVmSystemApertureHighAddrMsb,
       R::HubpVmSystemApertureHighAddrLsb, vm.aperture_high, nullptr},
      {R::HubpVmContext0PageTableBaseAddrMsb, Fd::HubpVmContext0PageTableBaseAddrMsb_VmContext0PageTableBaseAddrMsb,
       R::HubpVmContext0PageTableBaseAddrLsb, vm.context0_base, nullptr},
      {R::HubpVmContext0PageTableStartAddrMsb, Fd::HubpVmContext0PageTableStartAddrMsb_VmContext0PageTableStartAddrMsb,
       R::HubpVmContext0PageTableStartAddrLsb, vm.context0_start, nullptr},
      {R::HubpVmContext0PageTableEndAddrMsb, Fd::HubpVmContext0PageTableEndAddrMsb_VmContext0PageTableEndAddrMsb,
       R::HubpVmContext0PageTableEndAddrLsb, vm.context0_end, nullptr},
      {R::HubpVmContext0FaultDefaultAddrMsb, Fd::HubpVmContext0FaultDefaultAddrMsb_VmContext0ProtectionFaultDefaultAddrMsb,
       R::HubpVmContext0FaultDefaultAddrLsb, vm.context0_fault_default, &fault_system},
  };
  for (const Pair& p : pairs) {
    if (!amd_fits(registers_, p.field, uint32_t(p.page >> 32)) || (p.page >> 32) > 0xFFFF'FFFFull) [[unlikely]] return S::BadArgument;
  }
  for (const Pair& p : pairs) {
    const S status = write_pages(p.msb, p.field, p.lsb, pipe, p.page, p.extra);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update(registers_, R::HubpVmMxL1TlbCntl, pipe,
                    {{Fd::HubpVmMxL1TlbCntl_EnableL1Tlb, 1}, {Fd::HubpVmMxL1TlbCntl_SystemAccessMode, kSystemAccessMode}});
}

AmdDisplayStatus AmdDisplayHubp::write_address(AmdDisplayReg low, AmdDisplayReg high, uint32_t pipe, uint64_t address) {
  // High register first; the low register (its write latches on the luma plane) last.
  if (!registers_.write(high, pipe, uint32_t(address >> 32))) [[unlikely]] return S::MissingRegister;
  return registers_.write(low, pipe, uint32_t(address)) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHubp::flip(uint32_t pipe, const AmdDisplayPlaneAddress& a, bool immediate, const AmdDisplayPlaneAddress* right) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const AmdDisplayPlaneAddress* planes[2] = {&a, right};
  const driver::RegisterField high = registers_.field(Fd::DcsurfPrimarySurfaceAddressHigh_PrimarySurfaceAddressHigh);
  if (high.bits == 0) [[unlikely]] return S::MissingRegister;
  const uint64_t limit = high.bits >= 32 ? ~0ull : (1ull << (32 + high.bits));
  for (const AmdDisplayPlaneAddress* p : planes) {
    if (p == nullptr) continue;
    const uint64_t all[4] = {p->luma, p->chroma, p->meta, p->meta_c};
    for (const uint64_t address : all) {
      if ((address & (kSurfaceAlignment - 1)) != 0 || address >= limit) [[unlikely]] return S::BadArgument;
    }
  }
  if (a.luma == 0) [[unlikely]] return S::BadArgument;
  // The flip type goes first so the address writes latch with it.
  S status = amd_update_field(registers_, Fd::DcsurfFlipControl_SurfaceFlipType, pipe, immediate ? 1 : 0);
  if (status != S::Ok) [[unlikely]] return status;
  if (right != nullptr) {
    if (right->meta != 0) {
      status = write_address(R::DcsurfSecondaryMetaSurfaceAddress, R::DcsurfSecondaryMetaSurfaceAddressHigh, pipe, right->meta);
      if (status != S::Ok) [[unlikely]] return status;
    }
    status = write_address(R::DcsurfSecondarySurfaceAddress, R::DcsurfSecondarySurfaceAddressHigh, pipe, right->luma);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (a.meta_c != 0) {
    status = write_address(R::DcsurfPrimaryMetaSurfaceAddressC, R::DcsurfPrimaryMetaSurfaceAddressHighC, pipe, a.meta_c);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (a.meta != 0) {
    status = write_address(R::DcsurfPrimaryMetaSurfaceAddress, R::DcsurfPrimaryMetaSurfaceAddressHigh, pipe, a.meta);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (a.chroma != 0) {
    status = write_address(R::DcsurfPrimarySurfaceAddressC, R::DcsurfPrimarySurfaceAddressHighC, pipe, a.chroma);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return write_address(R::DcsurfPrimarySurfaceAddress, R::DcsurfPrimarySurfaceAddressHigh, pipe, a.luma);
}

AmdDisplayStatus AmdDisplayHubp::flip_pending(uint32_t pipe, bool* pending) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::DcsurfFlipControl_SurfaceFlipPending, pipe, &value)) [[unlikely]] return S::MissingRegister;
  *pending = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubp::earliest_in_use(uint32_t pipe, uint64_t* address) {
  uint32_t low = 0, high = 0;
  if (!registers_.read_field(Fd::DcsurfSurfaceEarliestInuse_SurfaceEarliestInuseAddress, pipe, &low)) [[unlikely]] return S::MissingRegister;
  if (!registers_.read_field(Fd::DcsurfSurfaceEarliestInuseHigh_SurfaceEarliestInuseAddressHigh, pipe, &high)) [[unlikely]] return S::MissingRegister;
  *address = uint64_t(high) << 32 | low;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubp::set_flip_interrupt(uint32_t pipe, bool enable) {
  return amd_update_field(registers_, Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipIntMask, pipe, enable ? 1 : 0);
}

AmdDisplayStatus AmdDisplayHubp::acknowledge_flip(uint32_t pipe) {
  return amd_update_field(registers_, Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipClear, pipe, 1);
}

AmdDisplayStatus AmdDisplayHubp::blank(uint32_t pipe) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  uint32_t value = 0;
  if (group_ == G::Dcn1) {
    S status = amd_update(registers_, R::DchubpCntl, pipe, {{Fd::DchubpCntl_HubpBlankEn, 1}, {Fd::DchubpCntl_HubpTtuDisable, 1}});
    if (status != S::Ok) [[unlikely]] return status;
    if (!registers_.read(R::DchubpCntl, pipe, &value)) [[unlikely]] return S::MissingRegister;
    if (value == 0) return S::Ok;   // a gated HUBP reads 0
    return amd_poll(registers_, Fd::DchubpCntl_HubpNoOutstandingReq, pipe, 1, time_, kBlankTimeoutDcn1Us, kBlankPollUs);
  }
  if (!registers_.read(R::DchubpCntl, pipe, &value)) [[unlikely]] return S::MissingRegister;
  if (value != 0) {
    const S status = amd_poll(registers_, Fd::DchubpCntl_HubpNoOutstandingReq, pipe, 1, time_, kBlankTimeoutUs, kBlankPollUs);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update(registers_, R::DchubpCntl, pipe, {{Fd::DchubpCntl_HubpBlankEn, 1}, {Fd::DchubpCntl_HubpTtuDisable, 0}});
}

AmdDisplayStatus AmdDisplayHubp::unblank(uint32_t pipe) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  return amd_update(registers_, R::DchubpCntl, pipe, {{Fd::DchubpCntl_HubpBlankEn, 0}, {Fd::DchubpCntl_HubpTtuDisable, 0}});
}

AmdDisplayStatus AmdDisplayHubp::blanked(uint32_t pipe, bool* in_blank) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::DchubpCntl_HubpInBlank, pipe, &value)) [[unlikely]] return S::MissingRegister;
  *in_blank = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubp::underflow(uint32_t pipe, bool* occurred) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::DchubpCntl_HubpUnderflowStatus, pipe, &value)) [[unlikely]] return S::MissingRegister;
  *occurred = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubp::clear_underflow(uint32_t pipe) {
  return amd_update_field(registers_, Fd::DchubpCntl_HubpUnderflowClear, pipe, 1);
}

AmdDisplayStatus AmdDisplayHubp::set_mall(uint32_t pipe, AmdDisplayMallUse use, bool cursor_in_mall) {
  if (!(group_ == G::Dcn32 || group_ == G::Dcn35 || uint8_t(group_) >= uint8_t(G::Dcn401))) [[unlikely]] return S::NotSupported;
  if (uint32_t(use) > 2) [[unlikely]] return S::BadArgument;
  const bool subvp = use == AmdDisplayMallUse::SubViewport;
  // SubVP: no cursor caching; FORCE_ONE_ROW_FOR_FRAME and CURSOR_REQ_MODE = 1. Otherwise both back to 0.
  S status = amd_update(registers_, R::DchubpMallConfig, pipe,
                        {{Fd::DchubpMallConfig_UseMallSel, uint32_t(use)}, {Fd::DchubpMallConfig_UseMallForCursor, (cursor_in_mall && !subvp) ? 1u : 0u}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::DchubpVmpgConfig_ForceOneRowForFrame, pipe, subvp ? 1 : 0);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::CursorControl_CursorReqMode, pipe, subvp ? 1 : 0);
}

AmdDisplayStatus AmdDisplayHubp::set_cursor(uint32_t pipe, uint32_t dpp, const AmdDisplayCursor& c) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  uint32_t pitch = 0;
  if (!cursor_pitch_code(c.pitch, &pitch)) [[unlikely]] return S::BadArgument;
  if (c.width == 0 || c.height == 0 || c.width > kMaxCursorSize || c.height > kMaxCursorSize || c.width > c.pitch) [[unlikely]] return S::BadArgument;
  if ((c.address & (kSurfaceAlignment - 1)) != 0 || c.address == 0) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::CursorControl_CursorMode, uint32_t(c.mode))) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::DppCursor0Control_Cur0Mode, uint32_t(c.mode))) [[unlikely]] return S::BadArgument;
  if (c.magnify && !registers_.has_field(Fd::CursorControl_Cursor2xMagnify)) [[unlikely]] return S::NotSupported;
  if (!amd_fits(registers_, Fd::CursorSurfaceAddressHigh_CursorSurfaceAddressHigh, uint32_t(c.address >> 32)) || (c.address >> 32) > 0xFFFF'FFFFull) [[unlikely]] {
    return S::BadArgument;
  }
  if (!registers_.has(R::CursorControl, pipe) || !registers_.has(R::DppCursor0Control, dpp)) [[unlikely]] return S::MissingRegister;

  S status = write_address(R::CursorSurfaceAddress, R::CursorSurfaceAddressHigh, pipe, c.address);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::CursorSize, pipe, {{Fd::CursorSize_CursorWidth, c.width}, {Fd::CursorSize_CursorHeight, c.height}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::CursorControl, pipe,
                      {{Fd::CursorControl_CursorMode, uint32_t(c.mode)},
                       {Fd::CursorControl_CursorPitch, pitch},
                       {Fd::CursorControl_CursorLinesPerChunk, amd_display_cursor_lines_per_chunk(c)}});
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has_field(Fd::CursorControl_Cursor2xMagnify)) {
    status = amd_update_field(registers_, Fd::CursorControl_Cursor2xMagnify, pipe, c.magnify ? 1 : 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = amd_update(registers_, R::CursorSettings, pipe,
                      {{Fd::CursorSettings_Cursor0DstYOffset, 0}, {Fd::CursorSettings_Cursor0ChunkHdlAdjust, kCursorChunkHdlAdjust}});
  if (status != S::Ok) [[unlikely]] return status;
  // DPP mirror: the mode (and the expansion mode, 0 = dynamic) and the monochrome colours.
  status = amd_update(registers_, R::DppCursor0Control, dpp, {{Fd::DppCursor0Control_Cur0Mode, uint32_t(c.mode)}, {Fd::DppCursor0Control_Cur0ExpansionMode, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::DppCursor0Color0_Cur0Color0, dpp, c.colour0 & 0xFFFFFF);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DppCursor0Color1_Cur0Color1, dpp, c.colour1 & 0xFFFFFF);
}

AmdDisplayStatus AmdDisplayHubp::set_cursor_position(uint32_t pipe, uint32_t dpp, uint32_t x, uint32_t y, uint32_t hot_x, uint32_t hot_y,
                                                     uint32_t dst_x_offset, bool enable) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const AmdFieldValue checks[] = {
      {Fd::CursorPosition_CursorXPosition, x}, {Fd::CursorPosition_CursorYPosition, y},
      {Fd::CursorHotSpot_CursorHotSpotX, hot_x}, {Fd::CursorHotSpot_CursorHotSpotY, hot_y},
      {Fd::CursorDstOffset_CursorDstXOffset, dst_x_offset},
  };
  for (const AmdFieldValue& f : checks) {
    if (!amd_fits(registers_, f.field, f.value)) [[unlikely]] return S::BadArgument;
  }
  if (!registers_.has(R::CursorPosition, pipe) || !registers_.has(R::DppCursor0Control, dpp)) [[unlikely]] return S::MissingRegister;
  S status = amd_update(registers_, R::CursorPosition, pipe, {checks[0], checks[1]});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::CursorHotSpot, pipe, {checks[2], checks[3]});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::CursorDstOffset, pipe, {checks[4]});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::CursorControl_CursorEnable, pipe, enable ? 1 : 0);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DppCursor0Control_Cur0Enable, dpp, enable ? 1 : 0);
}

}  // namespace hardware::amd_display
