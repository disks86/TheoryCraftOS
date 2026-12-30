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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPreamble.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;

bool address_ok(uint64_t address, uint64_t alignment) { return address < kAddressLimit && address % alignment == 0; }

uint32_t hi40(uint64_t address) { return static_cast<uint32_t>(address >> 40) & 0xFFu; }

static_assert(st::kSpiShaderUserAccumPs3 == st::kSpiShaderUserAccumPs0 + 12 && st::kComputeUserAccum3 == st::kComputeUserAccum0 + 12 &&
                  st::kSpiShaderUserAccumVs3 == st::kSpiShaderUserAccumVs0 + 12 &&
                  st::kSpiShaderUserAccumEsgs3 == st::kSpiShaderUserAccumEsgs0 + 12 &&
                  st::kSpiShaderUserAccumLshs3 == st::kSpiShaderUserAccumLshs0 + 12,
              "the four user-accumulator registers of each stage are consecutive");

void accumulators(PreambleList& l, uint32_t first) {
  for (uint32_t i = 0; i < 4; ++i) l.add(first + 4 * i, 0);
}

}  // namespace

uint32_t db_rmi_l2_cache_control(bool depth_in_gl2) {
  using namespace st;
  const uint32_t wr = depth_in_gl2 ? en::WritePolicy::kCacheLruWr : en::WritePolicy::kCacheStream;
  const uint32_t rd = depth_in_gl2 ? en::ReadPolicy::kCacheLruRd : en::ReadPolicy::kCacheNoa;
  return kDbRmiL2CacheControl_ZWrPolicy.place(wr) | kDbRmiL2CacheControl_SWrPolicy.place(wr) |
         kDbRmiL2CacheControl_HtileWrPolicy.place(wr) | kDbRmiL2CacheControl_ZRdPolicy.place(rd) |
         kDbRmiL2CacheControl_SRdPolicy.place(rd) | kDbRmiL2CacheControl_HtileRdPolicy.place(rd);
}

uint32_t cb_rmi_gl2_cache_control(uint32_t render_backends) {
  using namespace st;
  const uint32_t stream = en::WritePolicy::kCacheStream, noa = en::ReadPolicy::kCacheNoa;
  const bool few = render_backends <= 4;
  const uint32_t meta_wr = few ? en::WritePolicy::kCacheLruWr : stream;
  const uint32_t meta_rd = few ? en::ReadPolicy::kCacheLruRd : noa;
  return kCbRmiGl2CacheControl_ColorWrPolicy.place(stream) | kCbRmiGl2CacheControl_FmaskWrPolicy.place(stream) |
         kCbRmiGl2CacheControl_ColorRdPolicy.place(noa) | kCbRmiGl2CacheControl_FmaskRdPolicy.place(noa) |
         kCbRmiGl2CacheControl_CmaskWrPolicy.place(meta_wr) | kCbRmiGl2CacheControl_DccWrPolicy.place(meta_wr) |
         kCbRmiGl2CacheControl_CmaskRdPolicy.place(meta_rd) | kCbRmiGl2CacheControl_DccRdPolicy.place(meta_rd);
}

bool compute_preamble(const PreambleSetup& s, PreambleList* out) {
  if (!address_ok(s.compute_border_color_table, 256) || !address_ok(s.shader_region, 1)) [[unlikely]] return false;
  using namespace st;
  PreambleList l;
  l.add(kCpCoherStartDelay, kCpCoherStartDelay_StartDelayCount.place(kCoherStartDelay));
  l.add(kTaCsBcBaseAddr, static_cast<uint32_t>(s.compute_border_color_table >> 8));
  l.add(kTaCsBcBaseAddrHi, kTaBcBaseAddrHi_Address.place(hi40(s.compute_border_color_table)));
  l.add(kComputePgmHi, kComputePgmHi_Data.place(hi40(s.shader_region)));
  accumulators(l, kComputeUserAccum0);
  l.add(kComputeDispatchTunnel, 0);
  if (!l.ok) [[unlikely]] return false;
  *out = l;
  return true;
}

bool graphics_preamble(const PreambleSetup& s, PreambleList* out) {
  if (!address_ok(s.border_color_table, 256) || !address_ok(s.shader_region, 1) || s.pc_lines < 6 || s.render_backends == 0) [[unlikely]] {
    return false;
  }
  using namespace st;
  const uint32_t max_alloc = s.pc_lines / 3 - 1;
  if (max_alloc > 0xFFFF) [[unlikely]] return false;
  PreambleList l;
  l.add(kSpiShaderPgmRsrc3Ps, kSpiShaderPgmRsrc3Ps_CuEn.place(0xFFFF) | kSpiShaderPgmRsrc3Ps_WaveLimit.place(0x3F));
  l.add(kSpiShaderReqCtrlPs, kSpiShaderReqCtrlPs_SoftGroupingEn.place(1) | kSpiShaderReqCtrlPs_NumberOfRequestsPerCu.place(3));
  accumulators(l, kSpiShaderUserAccumPs0);
  l.add(kSpiShaderPgmRsrc4Vs, kSpiShaderPgmRsrc4Ps_CuEn.place(0xFFFF));   // GFX10 only
  l.add(kSpiShaderReqCtrlVs, 0);                                           // GFX10 only
  accumulators(l, kSpiShaderUserAccumVs0);                                 // GFX10 only
  l.add(kSpiShaderPgmRsrc4Ps, kSpiShaderPgmRsrc4Ps_CuEn.place(0xFFFF));   // GFX10 only: compute units 16-31
  l.add(kSpiShaderPgmRsrc4Hs, kSpiShaderPgmRsrc4Ps_CuEn.place(0xFFFF));   // GFX10 only
  accumulators(l, kSpiShaderUserAccumEsgs0);
  l.add(kSpiShaderPgmHiEs, kSpiShaderPgmHiPs_MemBase.place(hi40(s.shader_region)));
  l.add(kSpiShaderPgmHiLs, kSpiShaderPgmHiPs_MemBase.place(hi40(s.shader_region)));
  l.add(kSpiShaderPgmRsrc3Hs, kSpiShaderPgmRsrc3Hs_CuEn.place(0xFFFF) | kSpiShaderPgmRsrc3Hs_WaveLimit.place(0x3F));
  accumulators(l, kSpiShaderUserAccumLshs0);
  l.add(kDbDfsmControl, kDbDfsmControl_PunchoutMode.place(en::DbDfsmControlPunchoutMode::kForceOff));   // GFX10 only
  l.add(kDbRmiL2CacheControl, db_rmi_l2_cache_control(s.depth_in_gl2));
  l.add(kCbRmiGl2CacheControl, cb_rmi_gl2_cache_control(s.render_backends));
  l.add(kTaBcBaseAddr, static_cast<uint32_t>(s.border_color_table >> 8));
  l.add(kTaBcBaseAddrHi, kTaBcBaseAddrHi_Address.place(hi40(s.border_color_table)));
  l.add(kPaSuSmallPrimFilterCntl, kPaSuSmallPrimFilterCntl_SmallPrimFilterEnable.place(1));
  l.add(kVgtHosMaxTessLevel, kMaxTessLevelBits);
  l.add(kVgtEsgsRingItemsize, kVgtEsgsRingItemsize_Itemsize.place(1));
  l.add(kVgtTessDistribution, kVgtTessDistribution_AccumIsoline.place(12) | kVgtTessDistribution_AccumTri.place(30) |
                                  kVgtTessDistribution_AccumQuad.place(24) | kVgtTessDistribution_DonutSplit.place(24) |
                                  kVgtTessDistribution_TrapSplit.place(6));
  l.add(kPaScBinnerCntl1, kPaScBinnerCntl1_MaxAllocCount.place(max_alloc) | kPaScBinnerCntl1_MaxPrimPerBatch.place(1023));
  l.add(kPaScNggModeCntl, kPaScNggModeCntl_MaxDeallocsInWave.place(512));
  l.add(kVgtVertexReuseBlockCntl, kVgtVertexReuseBlockCntl_VtxReuseDepth.place(14));
  l.add(kGeIndxOffset, 0);
  l.add(kGeMinVtxIndx, 0);
  l.add(kGeMaxVtxIndx, 0xFFFFFFFFu);
  l.add(kVgtInstanceBaseId, 0);
  l.add(kGeStereoCntl, 0);
  l.add(kGeUserVgprEn, 0);
  l.add(kPaSuLineStippleValue, 0);
  l.add(kPaScLineStippleState, 0);
  if (!l.ok) [[unlikely]] return false;
  *out = l;
  return true;
}

}  // namespace hardware::amd_navi1x
