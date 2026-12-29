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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPreamble.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;

// Collects entries; reports failure when the output is too short.
class EntryList {
 public:
  explicit EntryList(ArrayView<PreambleEntry> out) : out_(out) {}
  void add(const pipe::PipeReg& reg, uint32_t value) {
    PreambleEntry* slot = out_.try_at(count_);
    if (!slot) [[unlikely]] {
      overflow_ = true;
      return;
    }
    *slot = PreambleEntry{reg, value};
    ++count_;
  }
  uint32_t result() const { return overflow_ ? 0 : count_; }

 private:
  ArrayView<PreambleEntry> out_;
  uint32_t count_ = 0;
  bool overflow_ = false;
};

}  // namespace

uint32_t preamble_registers(const PreambleInput& in, ArrayView<PreambleEntry> out) {
  if (!in.chip || !in.topology || in.shader_region >= kAddressLimit || in.border_color_table >= kAddressLimit ||
      (in.border_color_table & 0xFF) != 0) [[unlikely]] {
    return 0;
  }
  const uint32_t min_cus = min_good_cus_per_sa(*in.topology);
  if (min_cus == 0 || in.chip->pc_lines < 6) [[unlikely]] return 0;
  const uint32_t pgm_hi = static_cast<uint32_t>(in.shader_region >> 40);
  const uint32_t bc_lo = static_cast<uint32_t>(in.border_color_table >> 8);
  const uint32_t bc_hi = static_cast<uint32_t>(in.border_color_table >> 40);
  CacheControlRequest cache = in.cache;
  if (cache.render_backends == 0) cache.render_backends = in.topology->active_rbs;
  const PsCuMasks ps = ps_cu_masks(min_cus);

  EntryList list(out);
  // Compute.
  list.add(pipe::kCpCoherStartDelay, pipe::kCpCoherStartDelay_StartDelayCount.place(kPreambleCoherStartDelay));
  list.add(pipe::kTaCsBcBaseAddr, bc_lo);
  list.add(pipe::kTaCsBcBaseAddrHi, pipe::kTaCsBcBaseAddrHi_Address.place(bc_hi));
  list.add(pipe::kComputePgmHi, pipe::kComputePgmHi_Data.place(pgm_hi));
  list.add(pipe::kComputeUserAccum0, 0);
  list.add(pipe::kComputeUserAccum1, 0);
  list.add(pipe::kComputeUserAccum2, 0);
  list.add(pipe::kComputeUserAccum3, 0);
  list.add(pipe::kComputeDispatchTunnel, 0);
  // Graphics: shader registers.
  list.add(pipe::kSpiShaderPgmRsrc3Ps, spi_shader_pgm_rsrc3_ps(ps));
  list.add(pipe::kSpiShaderPgmRsrc4Ps, spi_shader_pgm_rsrc4_ps(ps));
  list.add(pipe::kSpiShaderReqCtrlPs,
           pipe::kSpiShaderReqCtrlPs_SoftGroupingEn.place(1) | pipe::kSpiShaderReqCtrlPs_NumberOfRequestsPerCu.place(3));
  list.add(pipe::kSpiShaderUserAccumPs0, 0);
  list.add(pipe::kSpiShaderUserAccumPs1, 0);
  list.add(pipe::kSpiShaderUserAccumPs2, 0);
  list.add(pipe::kSpiShaderUserAccumPs3, 0);
  list.add(pipe::kSpiShaderPgmRsrc4Vs, spi_shader_pgm_rsrc4_all_cus());
  list.add(pipe::kSpiShaderUserAccumEsgs0, 0);
  list.add(pipe::kSpiShaderUserAccumEsgs1, 0);
  list.add(pipe::kSpiShaderUserAccumEsgs2, 0);
  list.add(pipe::kSpiShaderUserAccumEsgs3, 0);
  list.add(pipe::kSpiShaderPgmHiEs, pipe::kSpiShaderPgmHiEs_MemBase.place(pgm_hi));
  list.add(pipe::kSpiShaderPgmHiLs, pipe::kSpiShaderPgmHiLs_MemBase.place(pgm_hi));
  list.add(pipe::kSpiShaderPgmRsrc3Hs, spi_shader_pgm_rsrc3_hs());
  list.add(pipe::kSpiShaderPgmRsrc4Hs, spi_shader_pgm_rsrc4_all_cus());
  list.add(pipe::kSpiShaderUserAccumLshs0, 0);
  list.add(pipe::kSpiShaderUserAccumLshs1, 0);
  list.add(pipe::kSpiShaderUserAccumLshs2, 0);
  list.add(pipe::kSpiShaderUserAccumLshs3, 0);
  // Graphics: context registers.
  list.add(pipe::kDbDfsmControl, pipe::kDbDfsmControl_PunchoutMode.place(pipe::en::DbDfsmControlPunchoutMode::kForceOff));
  list.add(pipe::kDbRmiL2CacheControl, db_rmi_l2_cache_control(cache));
  list.add(pipe::kCbRmiGl2CacheControl, cb_rmi_gl2_cache_control(cache));
  list.add(pipe::kTaBcBaseAddr, bc_lo);
  list.add(pipe::kTaBcBaseAddrHi, pipe::kTaBcBaseAddrHi_Address.place(bc_hi));
  list.add(pipe::kPaSuSmallPrimFilterCntl, pipe::kPaSuSmallPrimFilterCntl_SmallPrimFilterEnable.place(1));
  list.add(pipe::kVgtHosMaxTessLevel, kHosMaxTessLevel);
  list.add(pipe::kVgtEsgsRingItemsize, pipe::kVgtEsgsRingItemsize_Itemsize.place(1));
  list.add(pipe::kVgtTessDistribution,
           pipe::kVgtTessDistribution_AccumIsoline.place(12) | pipe::kVgtTessDistribution_AccumTri.place(30) |
               pipe::kVgtTessDistribution_AccumQuad.place(24) | pipe::kVgtTessDistribution_DonutSplit.place(24) |
               pipe::kVgtTessDistribution_TrapSplit.place(6));
  list.add(pipe::kPaScBinnerCntl1, pipe::kPaScBinnerCntl1_MaxAllocCount.place(binning_max_alloc_count(*in.chip) - 1u) |
                                       pipe::kPaScBinnerCntl1_MaxPrimPerBatch.place(kPreambleMaxPrimPerBatch));
  list.add(pipe::kPaScNggModeCntl, pipe::kPaScNggModeCntl_MaxDeallocsInWave.place(kPreambleMaxDeallocsInWave));
  list.add(pipe::kVgtVertexReuseBlockCntl, pipe::kVgtVertexReuseBlockCntl_VtxReuseDepth.place(kPreambleVertexReuseBlock));
  list.add(pipe::kSxPsDownconvertControl, 0xFF);
  list.add(pipe::kVgtDrawPayloadCntl, pipe::kVgtDrawPayloadCntl_EnVrsRate.place(1));
  // Graphics: user-config registers.
  list.add(pipe::kGeIndxOffset, 0);
  list.add(pipe::kGeMinVtxIndx, 0);
  list.add(pipe::kGeMaxVtxIndx, 0xFFFFFFFFu);
  list.add(pipe::kVgtInstanceBaseId, 0);
  list.add(pipe::kGeStereoCntl, 0);
  list.add(pipe::kGeUserVgprEn, 0);
  list.add(pipe::kPaSuLineStippleValue, 0);
  list.add(pipe::kPaScLineStippleState, 0);
  return list.result();
}

bool emit_preamble(AmdCorePm4Writer& w, const PreambleInput& input) {
  PreambleEntry entries[kPreambleEntries];
  const uint32_t count = preamble_registers(input, entries);
  if (count == 0) [[unlikely]] {
    w.refuse();
    return false;
  }
  for (uint32_t i = 0; i < count; ++i) set_pipe_reg(w, entries[i].reg, entries[i].value);
  return w.ok();
}

}  // namespace hardware::amd_navi2x
