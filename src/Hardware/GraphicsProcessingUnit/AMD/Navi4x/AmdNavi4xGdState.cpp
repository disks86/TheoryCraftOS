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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdState.hpp"

namespace hardware::amd_navi4x::gd {

namespace e = gfx::enums;
namespace d = gfx::desc;
using namespace gfx;

static_assert(uint32_t(CompareFunc::kLessEqual) == e::kCompareFrag_FragLequal && uint32_t(CompareFunc::kAlways) == e::kCompareFrag_FragAlways &&
              uint32_t(CompareFunc::kNotEqual) == e::kCompareFrag_FragNotequal, "ZFUNC takes the CompareFrag values");

// ---------------------------------------------------------------- RegList

void RegList::set(const GfxReg& reg, uint32_t value) {
  if (!ok_) [[unlikely]] return;
  RegWrite w;
  w.offset = reg.offset;
  w.space = reg.space;
  w.value = value;
  if (!writes_.push_back(w)) [[unlikely]] ok_ = false;
}

void RegList::set_run(const GfxReg& first, ArrayView<const uint32_t> values) {
  uint32_t offset = first.offset;
  for (uint32_t v : values) {
    set(GfxReg{offset, first.space}, v);
    offset += 4;
  }
}

void RegList::append(const RegList& other) {
  if (!other.ok_) [[unlikely]] {
    ok_ = false;
    return;
  }
  for (const RegWrite& w : other.writes()) set(GfxReg{w.offset, w.space}, w.value);
}

Optional<uint32_t> RegList::find(const GfxReg& reg) const {
  Optional<uint32_t> found;
  for (const RegWrite& w : writes()) {
    if (w.offset == reg.offset && w.space == reg.space) found = w.value;
  }
  return found;
}

namespace {
// The length of the run of consecutive registers of one space starting at writes[i] (at most the SET_*_REG limit).
uint64_t run_length(ArrayView<const RegWrite> writes, uint64_t i) {
  uint64_t n = 1;
  while (i + n < writes.size() && n < 0x3FFF && writes[i + n].space == writes[i].space && writes[i + n].offset == writes[i + n - 1].offset + 4) ++n;
  return n;
}
}  // namespace

uint32_t RegList::emit_words() const {
  const ArrayView<const RegWrite> all = writes();
  uint32_t words = 0;
  for (uint64_t i = 0; i < all.size();) {
    const uint64_t n = run_length(all, i);
    words += static_cast<uint32_t>(n) + 2;
    i += n;
  }
  return words;
}

namespace {
// The dword ranges of the three spaces on GFX12 (Navi4x.Registers.md: SH 0xB000-0xBFFF, context 0x28000-0x2FFFF, user configuration
// 0x30000-0x3FFFF). AmdCorePm4Writer::set_registers checks the kernel's narrower user-configuration range (to 0x30FFF), which leaves
// out the GFX12 ring and launch-guarantee registers at 0x31110 and up, so the packets are formed here.
struct SpaceRange {
  uint32_t start, end;
};
SpaceRange space_range(Space space) {
  switch (space) {
    case Space::kSh: return {0x2C00, 0x3000};
    case Space::kContext: return {0xA000, 0xC000};
    case Space::kUconfig: return {0xC000, 0x10000};
    case Space::kConfig: break;
  }
  return {0, 0};
}
}  // namespace

void RegList::emit(amd_core::AmdCorePm4Writer& writer) const {
  if (!ok_) [[unlikely]] {
    writer.refuse();
    return;
  }
  const ArrayView<const RegWrite> all = writes();
  for (uint64_t i = 0; i < all.size();) {
    const uint64_t n = run_length(all, i);
    const SpaceRange range = space_range(all[i].space);
    const uint32_t first = all[i].offset / 4;
    if (range.end == 0 || first < range.start || first >= range.end || n > range.end - first || writer.room() < n + 2) [[unlikely]] {
      writer.refuse();
      return;
    }
    writer.word(amd_core::pm4::type3_header(amd_core::pm4::register_range(all[i].space).opcode, static_cast<uint32_t>(n)));
    writer.word(first - range.start);
    for (uint64_t k = 0; k < n; ++k) writer.word(all[i + k].value);
    i += n;
  }
}

// ---------------------------------------------------------------- 11.2 preamble

bool preamble_registers(const PreambleInputs& in, RegList& out) {
  if ((in.border_color_address & 0xFF) != 0 || in.rb_mask == 0 || in.cu_mask == 0) [[unlikely]] return false;
  const uint32_t va32_hi = static_cast<uint32_t>(in.shader_window >> 32);
  const uint32_t mem_base = va32_hi >> 8;
  if (mem_base > kSpiShaderPgmHiPs_MemBase.mask() >> kSpiShaderPgmHiPs_MemBase.shift) [[unlikely]] return false;
  const uint32_t cu16 = in.cu_mask & 0xFFFFu;
  const uint32_t color_hint = in.color_in_gl2 ? kHintRegular : kHintNearNonTemporalFarRegular;
  const uint32_t depth_hint = in.depth_in_gl2 ? kHintRegular : kHintNearNonTemporalFarRegular;
  // CB_RMI_GL2_CACHE_CONTROL policies: LRU 0, stream 1 (write), no-allocate 2 (read) (11.2: stream write, no-allocate read by default).
  constexpr uint32_t kPolicyLru = 0, kPolicyStream = 1, kPolicyNoAlloc = 2;

  out.set(kSpiShaderPgmRsrc3Ps, kSpiShaderPgmRsrc3Ps_CuEn.place(cu16));
  out.set(kSpiShaderReqCtrlPs, kSpiShaderReqCtrlPs_SoftGroupingEn.place(1) | kSpiShaderReqCtrlPs_NumberOfRequestsPerCu.place(3));
  constexpr uint32_t zero4[4] = {0, 0, 0, 0};
  out.set_run(kSpiShaderUserAccumPs0, zero4);
  out.set_run(kSpiShaderUserAccumEsgs0, zero4);
  out.set_run(kSpiShaderUserAccumLshs0, zero4);
  out.set(kSpiShaderPgmHiEs, kSpiShaderPgmHiEs_MemBase.place(mem_base));
  out.set(kSpiShaderPgmHiLs, kSpiShaderPgmHiLs_MemBase.place(mem_base));
  out.set(kSpiShaderPgmHiPs, kSpiShaderPgmHiPs_MemBase.place(mem_base));
  // RSRC3_GS / _HS: the given values with the per-array CU enable bits (the low 16 bits) masked by the enabled units.
  out.set(kSpiShaderPgmRsrc3Gs, 0xFFFFFDFDu & (0xFFFF0000u | cu16));
  out.set(kSpiShaderPgmRsrc3Hs, 0xFFFFFFFFu & (0xFFFF0000u | cu16));
  out.set(kDbGl1InterfaceControl, 0);
  out.set(kDbMemTemporal, kDbMemTemporal_ZTemporalRead.place(depth_hint) | kDbMemTemporal_ZTemporalWrite.place(depth_hint) |
                              kDbMemTemporal_StencilTemporalRead.place(depth_hint) | kDbMemTemporal_StencilTemporalWrite.place(depth_hint) |
                              kDbMemTemporal_OcclusionTemporalWrite.place(kHintRegular));
  out.set(kDbViewportControl, 0);
  out.set(kDbSpiVrsCenterLocation, 0);
  out.set(kTaBcBaseAddr, static_cast<uint32_t>(in.border_color_address >> 8));
  out.set(kTaBcBaseAddrHi, kTaBcBaseAddrHi_Address.place(static_cast<uint32_t>(in.border_color_address >> 40)));
  out.set(kTaCsBcBaseAddr, static_cast<uint32_t>(in.border_color_address >> 8));
  out.set(kTaCsBcBaseAddrHi, kTaCsBcBaseAddrHi_Address.place(static_cast<uint32_t>(in.border_color_address >> 40)));
  out.set(kDbStencilOpval, kDbStencilOpval_Opval.place(1) | kDbStencilOpval_OpvalBf.place(1));
  out.set(kScMemTemporal, 0);   // every read and write hint regular (0)
  out.set(kScMemSpecRead, kScMemSpecRead_VrsSpeculativeRead.place(kSpecReadForceOn) | kScMemSpecRead_HizSpeculativeRead.place(kSpecReadForceOn) |
                              kScMemSpecRead_HisSpeculativeRead.place(kSpecReadForceOn));
  out.set(kPaScScreenScissorTl, 0);
  out.set(kPaScScreenScissorBr, kPaScScreenScissorBr_BrX.place(65535) | kPaScScreenScissorBr_BrY.place(65535));
  out.set(kPaScWindowScissorTl, 0);
  out.set(kPaScGenericScissorTl, 0);
  out.set(kPaScGenericScissorBr, kPaScGenericScissorBr_BrX.place(65535) | kPaScGenericScissorBr_BrY.place(65535));
  out.set(kPaScScreenExtentControl, 0);
  out.set(kPaScTileSteeringOverride, 0);
  out.set(kPaScVrsInfo, 0);
  const uint32_t wr = in.color_in_gl2 ? kPolicyLru : kPolicyStream, rd = in.color_in_gl2 ? kPolicyLru : kPolicyNoAlloc;
  out.set(kCbRmiGl2CacheControl, kCbRmiGl2CacheControl_ColorWrPolicy.place(wr) | kCbRmiGl2CacheControl_ColorRdPolicy.place(rd));
  out.set(kSpiBarycSsaaCntl, kSpiBarycSsaaCntl_CoveredCentroidIsCenter.place(1));
  out.set(kSxPsDownconvertControl, 0xFF);
  out.set(kPaClPointXRad, 0);
  out.set(kPaClPointYRad, 0);
  out.set(kPaClPointSize, 0);
  out.set(kPaClPointCullRad, 0);
  out.set(kPaClNaninfCntl, 0);
  out.set(kPaSuLineStippleCntl, 0);
  out.set(kPaSuLineStippleScale, 0);
  out.set(kPaSuSmallPrimFilterCntl, kPaSuSmallPrimFilterCntl_SmallPrimFilterEnable.place(1) | kPaSuSmallPrimFilterCntl_Sc1xmsaaCompatibleDisable.place(1));
  out.set(kPaSuPrimFilterCntl, 0);   // 16.2: the exclusion fields drop zero-area triangles
  out.set(kPaSuOverRasterizationCntl, 0);
  out.set(kPaStereoCntl, kPaStereoCntl_StereoMode.place(1));
  out.set(kVgtHosMaxTessLevel, 0x42800000u);   // 64.0f
  out.set(kVgtHosMinTessLevel, 0);
  out.set(kGeSeEnhance, 0);
  out.set(kGeIaEnhance, 0);
  out.set(kGeWdEnhance, 0);
  out.set(kVgtReuseOff, 0);
  out.set(kVgtDrawPayloadCntl, 0);
  out.set(kDbHtileSurface, 0);
  out.set(kVgtTessDistribution, kVgtTessDistribution_AccumIsoline.place(128) | kVgtTessDistribution_AccumTri.place(128) |
                                    kVgtTessDistribution_AccumQuad.place(128) | kVgtTessDistribution_DonutSplit.place(24) |
                                    kVgtTessDistribution_TrapSplit.place(6));
  out.set(kPaScHisInfo, 0);
  out.set(kPaScBinnerOutputTimeoutCounter, 0x800);
  out.set(kPaScBinnerCntl1, kPaScBinnerCntl1_MaxAllocCount.place(254) | kPaScBinnerCntl1_MaxPrimPerBatch.place(511));
  out.set(kPaScBinnerCntl2, kPaScBinnerCntl2_EnablePingPongBinOrder.place(1));
  out.set(kPaScNggModeCntl, kPaScNggModeCntl_MaxDeallocsInWave.place(64));
  out.set(kPaScShaderControl, kPaScShaderControl_RealignDquadsAfterNWaves.place(1));
  // CB_MEM0_INFO .. CB_MEM7_INFO: consecutive dwords from CB_MEM0_INFO.
  const uint32_t mem_info = kCbMem0Info_TemporalRead.place(color_hint) | kCbMem0Info_TemporalWrite.place(color_hint);
  const uint32_t mem8[8] = {mem_info, mem_info, mem_info, mem_info, mem_info, mem_info, mem_info, mem_info};
  out.set_run(kCbMem0Info, mem8);
  out.set(kGeMinVtxIndx, 0);
  out.set(kGeIndxOffset, 0);
  out.set(kGeMultiPrimIbResetEn, kGeMultiPrimIbResetEn_DisableForAutoIndex.place(1));
  out.set(kGeGsThrottle, kGeGsThrottle_T0.place(1) | kGeGsThrottle_T1.place(4) | kGeGsThrottle_T2.place(3) | kGeGsThrottle_StallCycles.place(0x40) |
                             kGeGsThrottle_Factor1.place(2) | kGeGsThrottle_Factor2.place(3) | kGeGsThrottle_EnableThrottle.place(0) |
                             kGeGsThrottle_NumInitGrps.place(0xFF));
  out.set(kGeMaxVtxIndx, 0xFFFFFFFFu);
  out.set(kVgtInstanceBaseId, 0);
  out.set(kGeStereoCntl, 0);
  out.set(kGeUserVgprEn, 0);
  out.set(kVgtPrimitiveidReset, 0);
  out.set(kGeVrsRate, 0);
  out.set(kPaSuLineStippleValue, 0);
  out.set(kPaScLineStippleState, 0);
  out.set(kSpiGrpLaunchGuaranteeEnable,
          kSpiGrpLaunchGuaranteeEnable_Enable.place(1) | kSpiGrpLaunchGuaranteeEnable_GsAssistEn.place(1) | kSpiGrpLaunchGuaranteeEnable_MrtAssistEn.place(1) |
              kSpiGrpLaunchGuaranteeEnable_GfxNumLockWgp.place(2) | kSpiGrpLaunchGuaranteeEnable_CsNumLockWgp.place(2) |
              kSpiGrpLaunchGuaranteeEnable_LockPeriod.place(1) | kSpiGrpLaunchGuaranteeEnable_LockMaintCount.place(1));
  out.set(kSpiGrpLaunchGuaranteeCtrl,
          kSpiGrpLaunchGuaranteeCtrl_NumMrtThreshold.place(3) | kSpiGrpLaunchGuaranteeCtrl_GfxPendingThreshold.place(4) |
              kSpiGrpLaunchGuaranteeCtrl_PriorityLostThreshold.place(4) | kSpiGrpLaunchGuaranteeCtrl_AllocSuccessThreshold.place(4) |
              kSpiGrpLaunchGuaranteeCtrl_CsWaveThresholdHigh.place(8));
  return out.ok();
}

void pixel_pipe_stat_control(amd_core::AmdCorePm4Writer& w, uint64_t rb_mask) {
  // Navi1x.md 11.9: EVENT_TYPE [5:0], EVENT_INDEX [11:8] (1 for PIXEL_PIPE_STAT_CONTROL). The mask dwords: counter id [8:0]... 0,
  // stride [10:9] = 2, the render-backend mask bits from bit 11 on, the rest in the next dword.
  w.word(amd_core::pm4::type3_header(kOpEventWrite, 2));
  w.word(e::kVgtEventType_PixelPipeStatControl | (1u << 8));
  w.word((2u << 9) | static_cast<uint32_t>(rb_mask << 11));
  w.word(static_cast<uint32_t>(rb_mask >> 21));
}

// ---------------------------------------------------------------- 11.2 geometry rings

namespace {
constexpr uint64_t round_64k(uint64_t v) { return (v + kRing64K - 1) & ~(kRing64K - 1); }
}  // namespace

Optional<GeometryRingLayout> geometry_ring_layout(uint32_t shader_engines) {
  if (shader_engines == 0 || shader_engines > 8) [[unlikely]] return {};
  GeometryRingLayout l;
  l.shader_engines = shader_engines;
  l.attribute_per_se = kAttributeRingPerSe;
  l.attribute_bytes = kAttributeRingPerSe * shader_engines;
  if (l.attribute_bytes > kAttributeRingTotalLimit) [[unlikely]] return {};
  const uint64_t se2 = uint64_t{shader_engines} * shader_engines;
  l.position_bytes = round_64k(uint64_t{kPositionRingEntries} * kRingEntryBytes * se2);
  l.primitive_bytes = round_64k(uint64_t{kPrimitiveRingEntries} * kRingEntryBytes * se2);
  l.attribute_offset = 0;
  l.position_offset = round_64k(l.attribute_bytes);
  l.primitive_offset = l.position_offset + l.position_bytes;
  l.total_bytes = l.primitive_offset + l.primitive_bytes;
  return l;
}

bool geometry_ring_registers(const GeometryRingLayout& l, uint64_t base, RegList& out) {
  static_assert(kPositionRingEntries % 2 == 0 && kPrimitiveRingEntries % 2 == 0, "11.2: even entry counts");
  if (l.shader_engines == 0 || l.attribute_per_se < kRing64K || (base & (kRing64K - 1)) != 0 || l.total_bytes == 0 ||
      ((base + l.total_bytes - 1) >> 32) != (base >> 32)) [[unlikely]] {
    return false;   // the rings must sit inside one 4 GiB window (the shader code's)
  }
  const uint64_t attribute = base + l.attribute_offset, position = base + l.position_offset, primitive = base + l.primitive_offset;
  const uint32_t first[4] = {
      0x12355123u,
      0x0001544Du,
      static_cast<uint32_t>(attribute >> 16),
      kSpiAttributeRingSize_MemSize.place(static_cast<uint32_t>(l.attribute_per_se / kRing64K - 1)) | kSpiAttributeRingSize_BigPage.place(0) |
          kSpiAttributeRingSize_L1Policy.place(1),
  };
  static_assert(kSpiGsThrottleCntl2.offset == kSpiGsThrottleCntl1.offset + 4 && kSpiAttributeRingBase.offset == kSpiGsThrottleCntl1.offset + 8 &&
                    kSpiAttributeRingSize.offset == kSpiGsThrottleCntl1.offset + 12,
                "11.2: one sequence from SPI_GS_THROTTLE_CNTL1");
  out.set_run(kSpiGsThrottleCntl1, first);
  constexpr uint32_t kScopeDevice = 2;
  const uint32_t second[4] = {
      static_cast<uint32_t>(position >> 16),
      kGePosRingSize_MemSize.place(kPositionRingEntries),
      static_cast<uint32_t>(primitive >> 16),
      kGePrimRingSize_MemSize.place(kPrimitiveRingEntries) | kGePrimRingSize_Scope.place(kScopeDevice) |
          kGePrimRingSize_PafTemporal.place(kHintHighTemporalStayDirty) | kGePrimRingSize_PabTemporal.place(kHintLastUseDiscard) |
          kGePrimRingSize_SpecDataRead.place(0) | kGePrimRingSize_ForceSeScope.place(1) | kGePrimRingSize_PabNofill.place(1),
  };
  static_assert(kGePosRingSize.offset == kGePosRingBase.offset + 4 && kGePrimRingBase.offset == kGePosRingBase.offset + 8 &&
                    kGePrimRingSize.offset == kGePosRingBase.offset + 12,
                "11.2: the four ring registers are written together");
  out.set_run(kGePosRingBase, second);
  return out.ok();
}

// ---------------------------------------------------------------- targets

namespace {
struct ColorFormatInfo {
  uint32_t swap;   // 11.8: memory order R,G,B,A is the standard swap; B,G,R,A (ZYXW) the alternate one
};
ColorFormatInfo color_info(ColorFormat f) {
  return ColorFormatInfo{f == ColorFormat::kB8G8R8A8Unorm ? e::kSurfaceSwap_SwapAlt : e::kSurfaceSwap_SwapStd};
}
bool dimension_ok(uint32_t width, uint32_t height) {
  return width != 0 && height != 0 && width <= kMaxSurfaceDimension && height <= kMaxSurfaceDimension;
}
}  // namespace

bool color_target_registers(const ColorTarget& t, RegList& out) {
  if (!dimension_ok(t.width, t.height) || (t.address & 0xFF) != 0 || t.pitch_texels < t.width || t.pitch_texels % 32 != 0 ||
      t.pitch_texels != linear_pitch_texels(t.width) || (t.address >> 48) != 0) [[unlikely]] {
    // A linear CB target has no pitch register: the hardware derives the pitch from MIP0_WIDTH aligned to 128 bytes, so only that
    // pitch can be rendered to.
    return false;
  }
  constexpr uint32_t kResourceType2D = 1;
  out.set(kCbColor0Base, static_cast<uint32_t>(t.address >> 8));
  out.set(kCbColor0View, 0);
  out.set(kCbColor0View2, 0);
  out.set(kCbColor0Attrib, 0);
  out.set(kCbColor0FdccControl, kCbColor0FdccControl_MaxUncompressedBlockSize.place(1) | kCbColor0FdccControl_EnableMaxCompFragOverride.place(1) |
                                    kCbColor0FdccControl_MaxCompFrags.place(0));
  out.set(kCbColor0Attrib2, kCbColor0Attrib2_Mip0Height.place(t.height - 1) | kCbColor0Attrib2_Mip0Width.place(t.width - 1));
  out.set(kCbColor0Attrib3, kCbColor0Attrib3_Mip0Depth.place(0) | kCbColor0Attrib3_ColorSwMode.place(0) | kCbColor0Attrib3_MaxMip.place(0) |
                                kCbColor0Attrib3_ResourceType.place(kResourceType2D));
  out.set(kCbColor0BaseExt, static_cast<uint32_t>(t.address >> 40));
  out.set(kCbColor0Info, kCbColor0Info_Format.place(e::kColorFormat_Color8888) | kCbColor0Info_NumberType.place(e::kSurfaceNumber_NumberUnorm) |
                             kCbColor0Info_CompSwap.place(color_info(t.format).swap) | kCbColor0Info_BlendClamp.place(1) |
                             kCbColor0Info_SimpleFloat.place(1) | kCbColor0Info_RoundMode.place(0));
  const uint32_t hint = t.color_in_gl2 ? kHintRegular : kHintNearNonTemporalFarRegular;
  out.set(kCbMem0Info, kCbMem0Info_TemporalRead.place(hint) | kCbMem0Info_TemporalWrite.place(hint));
  out.set(kSpiShaderColFormat, kSpiShaderColFormat_Col0ExportFormat.place(e::kSpiShaderExFormat_SpiShaderFp16Abgr));
  out.set(kCbShaderMask, kCbShaderMask_Output0Enable.place(0xF));
  out.set(kSxPsDownconvert, 0);
  // SX blend optimisations off for every target: the blend state is not analysed per draw.
  out.set(kSxBlendOptControl, 0x33333333u);
  return out.ok();
}

void no_color_target(RegList& out) {
  out.set(kCbColor0Info, kCbColor0Info_Format.place(e::kColorFormat_ColorInvalid));
  out.set(kSpiShaderColFormat, 0);
  out.set(kCbShaderMask, 0);
  out.set(kCbTargetMask, 0);
}

bool depth_target_registers(const DepthTarget& t, RegList& out) {
  if (!dimension_ok(t.width, t.height) || (t.address & 0xFFFF) != 0 || (t.address >> 48) != 0) [[unlikely]] return false;
  const uint32_t lo = static_cast<uint32_t>(t.address >> 8), hi = static_cast<uint32_t>(t.address >> 40);
  out.set(kDbDepthView, 0);
  out.set(kDbDepthView1, 0);
  out.set(kDbDepthSizeXy, kDbDepthSizeXy_XMax.place(t.width - 1) | kDbDepthSizeXy_YMax.place(t.height - 1));
  out.set(kDbZInfo, kDbZInfo_Format.place(e::kZFormat_Z32Float) | kDbZInfo_NumSamples.place(0) | kDbZInfo_SwMode.place(kSwMode64K2D) |
                        kDbZInfo_Maxmip.place(0));
  out.set(kDbStencilInfo, kDbStencilInfo_Format.place(e::kStencilFormat_StencilInvalid) | kDbStencilInfo_SwMode.place(kSwMode64K2D) |
                              kDbStencilInfo_TileStencilDisable.place(1));
  out.set(kDbZReadBase, lo);
  out.set(kDbZReadBaseHi, hi);
  out.set(kDbZWriteBase, lo);
  out.set(kDbZWriteBaseHi, hi);
  // No stencil plane: the stencil bases point at the depth plane (never written: format invalid).
  out.set(kDbStencilReadBase, lo);
  out.set(kDbStencilReadBaseHi, hi);
  out.set(kDbStencilWriteBase, lo);
  out.set(kDbStencilWriteBaseHi, hi);
  out.set(kPaScHizInfo, 0);   // no HiZ (16.2: revision 0; and nothing allocates the HiZ surface)
  out.set(kDbRenderOverride, kDbRenderOverride_ForceStencilRead.place(1));
  return out.ok();
}

void no_depth_target(RegList& out) {
  out.set(kDbZInfo, kDbZInfo_Format.place(e::kZFormat_ZInvalid));
  out.set(kDbStencilInfo, kDbStencilInfo_Format.place(e::kStencilFormat_StencilInvalid) | kDbStencilInfo_TileStencilDisable.place(1));
  out.set(kPaScHizInfo, 0);
  out.set(kDbRenderOverride, kDbRenderOverride_ForceStencilRead.place(1));
}

// ---------------------------------------------------------------- viewport

Optional<uint32_t> half_integer_bits(int64_t twice_value) {
  if (twice_value == 0) return uint32_t{0};
  const bool negative = twice_value < 0;
  const uint64_t m = negative ? uint64_t(0) - uint64_t(twice_value) : uint64_t(twice_value);
  if (m >= (1ull << 24)) [[unlikely]] return {};   // beyond the 24-bit significand
  const uint32_t top = 63u - static_cast<uint32_t>(__builtin_clzll(m));   // m in [2^top, 2^(top+1)), top <= 23
  // value = m / 2 = 1.f * 2^(top - 1): the significand holds m exactly.
  const uint32_t exponent = top - 1u + 127u;
  const uint32_t mantissa = static_cast<uint32_t>(m << (23u - top)) & 0x7FFFFFu;
  return (uint32_t{negative} << 31) | (exponent << 23) | mantissa;
}

bool viewport_registers(const Rect& v, const Rect& s, RegList& out) {
  constexpr int64_t kLimit = 16384;
  const auto in_range = [](const Rect& r) {
    return r.width != 0 && r.height != 0 && r.x >= -kLimit && r.y >= -kLimit && r.width <= 2 * kLimit && r.height <= 2 * kLimit &&
           int64_t{r.x} + r.width <= 2 * kLimit && int64_t{r.y} + r.height <= 2 * kLimit;
  };
  if (!in_range(v) || !in_range(s) || s.x < 0 || s.y < 0 || int64_t{s.x} + s.width > kLimit || int64_t{s.y} + s.height > kLimit) [[unlikely]] {
    return false;
  }
  // x' = x * w/2 + (x0 + w/2): scale = w / 2, offset = x0 + w / 2 (exact halves); depth [0, 1]: z scale 1, offset 0.
  const Optional<uint32_t> xs = half_integer_bits(int64_t{v.width}), xo = half_integer_bits(2 * int64_t{v.x} + v.width);
  const Optional<uint32_t> ys = half_integer_bits(int64_t{v.height}), yo = half_integer_bits(2 * int64_t{v.y} + v.height);
  if (!xs || !xo || !ys || !yo) [[unlikely]] return false;
  constexpr uint32_t kOne = 0x3F800000u;
  const uint32_t vport[6] = {*xs, *xo, *ys, *yo, kOne, 0};
  static_assert(kPaClVportZoffset.offset == kPaClVportXscale.offset + 20, "PA_CL_VPORT_* are six consecutive registers");
  out.set_run(kPaClVportXscale, vport);
  out.set(kPaScVportZmin0, 0);
  out.set(kPaScVportZmax0, kOne);
  // Guard band 1.0: primitives are clipped at the viewport edges (no guard band).
  const uint32_t gb[4] = {kOne, kOne, kOne, kOne};
  static_assert(kPaClGbHorzDiscAdj.offset == kPaClGbVertClipAdj.offset + 12, "PA_CL_GB_* are four consecutive registers");
  out.set_run(kPaClGbVertClipAdj, gb);
  const uint32_t x1 = static_cast<uint32_t>(s.x) + s.width, y1 = static_cast<uint32_t>(s.y) + s.height;
  // Viewport scissor: exclusive bottom-right; window scissor: the same rectangle.
  out.set(kPaScVportScissor0Tl, static_cast<uint32_t>(s.x) | (static_cast<uint32_t>(s.y) << 16));
  out.set(kPaScVportScissor0Br, kPaScVportScissor0Br_BrX.place(x1) | kPaScVportScissor0Br_BrY.place(y1));
  out.set(kPaScWindowScissorTl, kPaScWindowScissorTl_TlX.place(static_cast<uint32_t>(s.x)) | kPaScWindowScissorTl_TlY.place(static_cast<uint32_t>(s.y)));
  out.set(kPaScWindowScissorBr, kPaScWindowScissorBr_BrX.place(x1) | kPaScWindowScissorBr_BrY.place(y1));
  out.set(kPaClVteCntl, kPaClVteCntl_VportXScaleEna.place(1) | kPaClVteCntl_VportXOffsetEna.place(1) | kPaClVteCntl_VportYScaleEna.place(1) |
                            kPaClVteCntl_VportYOffsetEna.place(1) | kPaClVteCntl_VportZScaleEna.place(1) | kPaClVteCntl_VportZOffsetEna.place(1) |
                            kPaClVteCntl_VtxW0Fmt.place(1));
  out.set(kPaScModeCntl0, kPaScModeCntl0_VportScissorEnable.place(1));
  return out.ok();
}

// ---------------------------------------------------------------- fixed-function state

bool raster_registers(const RasterState& s, RegList& out) {
  if (s.cull > Cull::kBack || s.depth_func > CompareFunc::kAlways) [[unlikely]] return false;
  out.set(kPaSuScModeCntl, kPaSuScModeCntl_CullFront.place(s.cull == Cull::kFront) | kPaSuScModeCntl_CullBack.place(s.cull == Cull::kBack) |
                               kPaSuScModeCntl_Face.place(s.front_clockwise) | kPaSuScModeCntl_ProvokingVtxLast.place(0));
  out.set(kPaClClipCntl, kPaClClipCntl_DxClipSpaceDef.place(1) | kPaClClipCntl_DxLinearAttrClipEna.place(1));
  out.set(kPaSuVtxCntl, kPaSuVtxCntl_PixCenter.place(1) | kPaSuVtxCntl_RoundMode.place(2) | kPaSuVtxCntl_QuantMode.place(5));
  out.set(kDbDepthControl, kDbDepthControl_ZEnable.place(s.depth_test) | kDbDepthControl_ZWriteEnable.place(s.depth_test && s.depth_write) |
                               kDbDepthControl_Zfunc.place(static_cast<uint32_t>(s.depth_func)));
  out.set(kDbShaderControl, kDbShaderControl_ZOrder.place(e::kZOrder_EarlyZThenLateZ));
  out.set(kDbRenderControl, 0);
  uint32_t blend = kCbBlend0Control_DisableRop3.place(1);
  if (s.alpha_blend) {
    blend |= kCbBlend0Control_Enable.place(1) | kCbBlend0Control_ColorSrcblend.place(e::kBlendOp_BlendSrcAlpha) |
             kCbBlend0Control_ColorDestblend.place(e::kBlendOp_BlendOneMinusSrcAlpha) | kCbBlend0Control_ColorCombFcn.place(e::kCombFunc_CombDstPlusSrc) |
             kCbBlend0Control_AlphaSrcblend.place(e::kBlendOp_BlendSrcAlpha) | kCbBlend0Control_AlphaDestblend.place(e::kBlendOp_BlendOneMinusSrcAlpha) |
             kCbBlend0Control_AlphaCombFcn.place(e::kCombFunc_CombDstPlusSrc);
  }
  out.set(kCbBlend0Control, blend);
  out.set(kCbColorControl, kCbColorControl_Mode.place(s.color_write ? e::kCBMode_CbNormal : e::kCBMode_CbDisable) | kCbColorControl_Rop3.place(0xCC));
  out.set(kCbTargetMask, kCbTargetMask_Target0Enable.place(s.color_write ? 0xF : 0));
  return out.ok();
}

// ---------------------------------------------------------------- 11.4 descriptors

bool buffer_descriptor(const BufferDescriptor& b, ArrayView<uint32_t> out) {
  constexpr uint32_t kFormats[4] = {e::kGfx11Format_32Float, e::kGfx11Format_3232Float, e::kGfx11Format_323232Float, e::kGfx11Format_32323232Float};
  if (out.size() < 4 || b.stride >= 16384 || static_cast<uint32_t>(b.format) > 3 || b.components == 0 || b.components > 4 || (b.address >> 48) != 0)
      [[unlikely]] {
    return false;
  }
  const uint32_t sel_y = b.components > 1 ? kSelY : kSel0, sel_z = b.components > 2 ? kSelZ : kSel0, sel_w = b.components > 3 ? kSelW : kSel1;
  out[0] = static_cast<uint32_t>(b.address);
  out[1] = d::kSqBufRsrcWord1_BaseAddressHi.place(static_cast<uint32_t>(b.address >> 32)) | d::kSqBufRsrcWord1_Stride.place(b.stride);
  out[2] = b.num_records;
  out[3] = d::kSqBufRsrcWord3_DstSelX.place(kSelX) | d::kSqBufRsrcWord3_DstSelY.place(sel_y) | d::kSqBufRsrcWord3_DstSelZ.place(sel_z) |
           d::kSqBufRsrcWord3_DstSelW.place(sel_w) | d::kSqBufRsrcWord3_Format.place(kFormats[static_cast<uint32_t>(b.format)]) |
           d::kSqBufRsrcWord3_OobSelect.place(b.stride != 0 ? e::kSqBufRsrcWord3OobSelect_OobSelectStructured : e::kSqBufRsrcWord3OobSelect_OobSelectRaw) |
           d::kSqBufRsrcWord3_Type.place(0);
  return true;
}

bool attribute_ring_descriptor(uint64_t ring_address, uint32_t params, ArrayView<uint32_t> out) {
  if (out.size() < 4 || params > 32 || (ring_address & (kRing64K - 1)) != 0 || (ring_address >> 48) != 0) [[unlikely]] return false;
  const uint32_t stride = 16u * (params == 0 ? 1u : params);
  constexpr uint32_t kIndexStride64 = 2, kSwizzleEnable16 = 3;   // 64-lane index stride, 16-byte swizzle elements
  out[0] = static_cast<uint32_t>(ring_address);
  out[1] = d::kSqBufRsrcWord1_BaseAddressHi.place(static_cast<uint32_t>(ring_address >> 32)) | d::kSqBufRsrcWord1_Stride.place(stride) |
           d::kSqBufRsrcWord1_SwizzleEnable.place(kSwizzleEnable16);
  out[2] = 0xFFFFFFFFu;
  out[3] = d::kSqBufRsrcWord3_DstSelX.place(kSelX) | d::kSqBufRsrcWord3_DstSelY.place(kSelY) | d::kSqBufRsrcWord3_DstSelZ.place(kSelZ) |
           d::kSqBufRsrcWord3_DstSelW.place(kSelW) | d::kSqBufRsrcWord3_Format.place(e::kGfx11Format_32323232Float) |
           d::kSqBufRsrcWord3_IndexStride.place(kIndexStride64) |
           d::kSqBufRsrcWord3_OobSelect.place(e::kSqBufRsrcWord3OobSelect_OobSelectStructuredWithOffset);
  return true;
}

bool image_descriptor(const ImageDescriptor& im, ArrayView<uint32_t> out) {
  if (out.size() < 8 || !dimension_ok(im.width, im.height) || (im.address & 0xFF) != 0 || im.pitch_texels < im.width || im.pitch_texels % 32 != 0 ||
      im.pitch_texels > (1u << 16) || (im.address >> 48) != 0) [[unlikely]] {
    return false;
  }
  constexpr uint32_t kType2D = 9;
  const uint32_t w1 = im.width - 1, pitch1 = im.pitch_texels - 1;
  // Memory order B,G,R,A read as 8_8_8_8 (R in the lowest byte): swap the R and B selects.
  const bool bgra = im.format == ColorFormat::kB8G8R8A8Unorm;
  out[0] = static_cast<uint32_t>(im.address >> 8);
  out[1] = d::kSqImgRsrcWord1_BaseAddressHi.place(static_cast<uint32_t>(im.address >> 40)) | d::kSqImgRsrcWord1_MaxMip.place(0) |
           d::kSqImgRsrcWord1_Format.place(e::kGfx11Format_8888Unorm) | d::kSqImgRsrcWord1_BaseLevel.place(0) | d::kSqImgRsrcWord1_WidthLo.place(w1 & 3);
  out[2] = d::kSqImgRsrcWord2_WidthHi.place(w1 >> 2) | d::kSqImgRsrcWord2_Height.place(im.height - 1);
  out[3] = d::kSqImgRsrcWord3_DstSelX.place(bgra ? kSelZ : kSelX) | d::kSqImgRsrcWord3_DstSelY.place(kSelY) |
           d::kSqImgRsrcWord3_DstSelZ.place(bgra ? kSelX : kSelZ) | d::kSqImgRsrcWord3_DstSelW.place(kSelW) | d::kSqImgRsrcWord3_LastLevel.place(0) |
           d::kSqImgRsrcWord3_BcSwizzle.place(0) | d::kSqImgRsrcWord3_Type.place(kType2D) | d::kSqImgRsrcWord3_SwMode.place(0);
  out[4] = d::kSqImgRsrcWord4_Depth.place(pitch1 & 0x3FFF) | d::kSqImgRsrcWord4_PitchMsb.place(pitch1 >> 14) | d::kSqImgRsrcWord4_BaseArray.place(0);
  out[5] = d::kSqImgRsrcWord5_PerfMod.place(4);
  out[6] = d::kSqImgRsrcWord6_MaxUncompressedBlockSize.place(1);
  out[7] = 0;
  return true;
}

bool sampler_descriptor(const SamplerDescriptor& s, ArrayView<uint32_t> out) {
  if (out.size() < 4) [[unlikely]] return false;
  constexpr uint32_t kWrap = 0, kClampLastTexel = 2, kFilterPoint = 0, kFilterBilinear = 1;
  constexpr uint32_t kMaxLod = 17u << 8;   // 5.8 fixed point, clamped to 0..17 (11.4)
  const uint32_t clamp = s.clamp ? kClampLastTexel : kWrap, filter = s.linear ? kFilterBilinear : kFilterPoint;
  out[0] = d::kSqImgSampWord0_ClampX.place(clamp) | d::kSqImgSampWord0_ClampY.place(clamp) | d::kSqImgSampWord0_ClampZ.place(clamp);
  out[1] = d::kSqImgSampWord1_MinLod.place(0) | d::kSqImgSampWord1_MaxLod.place(kMaxLod);
  out[2] = d::kSqImgSampWord2_XyMagFilter.place(filter) | d::kSqImgSampWord2_XyMinFilter.place(filter) | d::kSqImgSampWord2_MipFilter.place(0);
  out[3] = 0;
  return true;
}

// ---------------------------------------------------------------- packets

uint32_t prim_type(Topology t) {
  constexpr uint32_t kTypes[3] = {e::kVgtDiPrimType_DiPtPointlist, e::kVgtDiPrimType_DiPtLinelist, e::kVgtDiPrimType_DiPtTrilist};
  const uint32_t i = static_cast<uint32_t>(t);
  return i < 3 ? kTypes[i] : e::kVgtDiPrimType_DiPtTrilist;
}

namespace {
void uconfig_index(amd_core::AmdCorePm4Writer& w, const GfxReg& reg, uint32_t index, uint32_t value) {
  const uint32_t reg_offset = reg.dword() - amd_core::pm4::register_range(Space::kUconfig).start;
  w.word(amd_core::pm4::type3_header(kOpSetUconfigRegIndex, 1));
  w.word((reg_offset & 0xFFFFu) | (index << 28));
  w.word(value);
}
}  // namespace

void primitive_type(amd_core::AmdCorePm4Writer& w, Topology t) {
  if (static_cast<uint32_t>(t) > 2) [[unlikely]] {
    w.refuse();
    return;
  }
  uconfig_index(w, kVgtPrimitiveType, kUconfigIndexPrimType, kVgtPrimitiveType_PrimType.place(prim_type(t)));
}

void num_instances(amd_core::AmdCorePm4Writer& w, uint32_t count) {
  w.word(amd_core::pm4::type3_header(kOpNumInstances, 0));
  w.word(count);
}

void draw_auto(amd_core::AmdCorePm4Writer& w, uint32_t count) {
  w.word(amd_core::pm4::type3_header(kOpDrawIndexAuto, 1));
  w.word(count);
  w.word(kDrawSourceAutoIndex);
}

void draw_indexed(amd_core::AmdCorePm4Writer& w, IndexType type, uint64_t buffer, uint32_t max_indices, uint32_t first, uint32_t count) {
  const uint32_t size = type == IndexType::k16 ? 2 : 4;
  if ((buffer & 1) != 0 || static_cast<uint32_t>(type) > 1 || first > max_indices || count > max_indices - first) [[unlikely]] {
    w.refuse();
    return;
  }
  uconfig_index(w, kVgtIndexType, kUconfigIndexIndexType,
                kVgtIndexType_IndexType.place(type == IndexType::k16 ? e::kVgtIndexTypeMode_VgtIndex16 : e::kVgtIndexTypeMode_VgtIndex32));
  w.word(amd_core::pm4::type3_header(kOpIndexBase, 1));
  w.word(static_cast<uint32_t>(buffer));
  w.word(static_cast<uint32_t>(buffer >> 32));
  w.word(amd_core::pm4::type3_header(kOpIndexBufferSize, 0));
  w.word(max_indices);
  const uint64_t start = buffer + uint64_t{first} * size;
  w.word(amd_core::pm4::type3_header(kOpDrawIndex2, 4));
  w.word(max_indices - first);
  w.word(static_cast<uint32_t>(start));
  w.word(static_cast<uint32_t>(start >> 32));
  w.word(count);
  w.word(kDrawSourceDma);
}

void event_write(amd_core::AmdCorePm4Writer& w, uint32_t event_type, uint32_t event_index) {
  if (event_type > 0x3F || event_index > 0xF) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(amd_core::pm4::type3_header(kOpEventWrite, 0));
  w.word(event_type | (event_index << 8));
}

}  // namespace hardware::amd_navi4x::gd
