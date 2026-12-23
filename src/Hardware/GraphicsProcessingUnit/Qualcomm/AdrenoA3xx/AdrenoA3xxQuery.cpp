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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
namespace pe = pkt_enums;

namespace {

constexpr uint32_t kSetConstantAddSource = 0x80000000u;   // bit 31: value + contents of the source register
constexpr uint32_t kSetConstantRegister = 0x4u << 16;     // bits 19:16 = 4: a register write
constexpr uint32_t kSetConstantBase = 0x2000;             // bits 15:0 hold the register offset minus 0x2000

uint64_t read64(ConstByteView v, uint32_t index) {
  uint64_t x = 0;
  for (uint32_t i = 0; i < 8; ++i) x |= uint64_t{v[index * 8 + i]} << (8 * i);
  return x;
}

uint64_t sample_sum(ConstByteView v) { return read64(v, 0) + read64(v, 4) + read64(v, 8) + read64(v, 12); }

}  // namespace

void emit_query_sample(StreamWriter& out, uint32_t offset) {
  if (offset % kQuerySampleAlignment != 0) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  out.packet(kOpSetConstant, {kSetConstantAddSource | kSetConstantRegister | (reg::kRbSampleCountAddr - kSetConstantBase), reg::kCpScratchReg4, offset});
  out.write_register(reg::kRbSampleCountControl, reg::kRbSampleCountControl_Copy.place(1));
  const uint32_t initiator = pkt::kDrawIndx_1_PrimType.place(pe::pc_di_primtype::kDiPtPointlistPsize) |
                             pkt::kDrawIndx_1_SourceSelect.place(pe::pc_di_src_sel::kDiSrcSelAutoIndex) |
                             pkt::kDrawIndx_1_VisCull.place(pe::pc_di_vis_cull_mode::kUseVisibility) | pkt::kDrawIndx_1_PreDrawInitiatorEnable.place(1);
  out.packet(pkt::kOpDrawIndx, {0, initiator, 0});
  out.event_write(pkt::kEventZpassDone);
  out.write_register(reg::kRbbmPerfctrCtl, 1);
  out.write_register(reg::kVbifPerfCntEn, reg::kVbifPerfCntEn_Cnt0.place(1) | reg::kVbifPerfCntEn_Cnt1.place(1) | reg::kVbifPerfCntEn_Pwrcnt0.place(1) |
                                              reg::kVbifPerfCntEn_Pwrcnt1.place(1) | reg::kVbifPerfCntEn_Pwrcnt2.place(1));
}

void emit_query_base(StreamWriter& out, uint32_t base) {
  if (base == 0 || base % kQuerySampleAlignment != 0) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  out.wait_for_idle();
  out.write_register(reg::kCpScratchReg4, base);
}

bool query_samples_passed(ConstByteView start, ConstByteView end, uint64_t* passed) {
  *passed = 0;
  if (start.size() < kQuerySampleBytes || end.size() < kQuerySampleBytes) [[unlikely]] return false;
  // Unsigned: a counter that wrapped still gives the right difference modulo 2^64.
  *passed = sample_sum(end) - sample_sum(start);
  return true;
}

}  // namespace hardware::adreno_a3xx
