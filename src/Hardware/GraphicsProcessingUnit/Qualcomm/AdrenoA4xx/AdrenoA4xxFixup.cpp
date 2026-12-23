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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFixup.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include <initializer_list>

namespace hardware::adreno_a4xx {

namespace {

void write_block(adreno_cs::StreamWriter& w, uint32_t first, std::initializer_list<uint32_t> values) {
  w.write_registers(first, ArrayView<const uint32_t>(values.begin(), values.size()));
}

}  // namespace

void power_on_fixup_shader(ArrayView<uint32_t> out) {
  if (out.size() < kFixupShaderDwords) [[unlikely]] return;
  out.first(kFixupShaderDwords).fill(0);
  uint32_t at = 0;
  auto pair = [&](uint32_t low, uint32_t high) {
    out[at++] = low;
    out[at++] = high;
  };
  // Runs A, B, C, A', B, C; each ends with its closing pair.
  for (uint32_t run = 0; run < 6; ++run) {
    for (uint32_t k = 0; k < 16; ++k) {
      switch (run % 3) {
        case 0: pair(run == 3 ? 0xFFFFFFFFu : 0u, 0x304CC300u + 4 * k); break;                        // A, A'
        case 1: pair(((4 * k + 2) << 16) | (4 * k), 0x63808003u + 0x00020004u * k); break;           // B
        default: pair(4 * k + 3, 0x80D00003u + 4 * k); break;                                         // C
      }
    }
    pair(0, run == 5 ? 0x03000000u : 0x400u);
  }
  // (the last 20 dwords stay zero)
}

void write_power_on_fixup(adreno_cs::StreamWriter& w) {
  constexpr uint32_t n = kFixupShaderUnits;
  w.wait_for_idle();                                                                   // 1
  w.write_register(reg::kSpModeControl, 0x18);                                        // 2
  w.write_register(reg::kTpl1TpModeControl, 2);
  w.wait_for_idle();                                                                   // 3
  write_block(w, reg::kHlsqControl0Reg, {0x800001a0, 0xfcfc0000, 0xcff3f3f0, 0xfcfcfcfc, 0xccfcfcfc});   // 4
  w.write_register(reg::kSpFsCtrlReg1, 0x80000000);                                   // 5
  w.write_register(reg::kHlsqUpdateControl, 0x38);                                    // 6
  w.write_register(reg::kHlsqModeControl, 3);
  w.write_register(reg::kHlsqUpdateControl, 0);
  w.write_register(reg::kTpl1TpFsTexCount, 0x8000);                                   // 7 (KGSL's TPL1_TP_TEX_TSIZE_1, dword 0x23a0)
  write_block(w, reg::kHlsqControl0Reg, {0x800001a0, 0xfcfc0000});                 // 8
  w.write_register(reg::kHlsqCsControlReg, 0x00018030u | (n << 24));                  // 9
  write_block(w, reg::kHlsqClNdrange0, {0xfd, 0x40, 0, 1, 0, 1, 0});               // 10
  write_block(w, reg::kHlsqClControl0, {0x0001201f, 0x0000f003});                  // 11
  w.write_register(reg::kHlsqClKernelConst, 0x0001800b);                              // 12
  write_block(w, reg::kHlsqClKernelGroupX, {1, 1, 1});                             // 13
  w.write_register(reg::kHlsqClWgOffset, 0x22);                                       // 14
  write_block(w, reg::kUcheInvalidate0, {0, 0x12});                                // 15
  w.write_register(reg::kHlsqModeControl, 3);                                         // 16
  w.write_register(reg::kSpSpCtrlReg, 0x00920000);                                    // 17
  w.write_register(reg::kSpInstrCacheCtrl, 0x260);
  w.write_register(reg::kSpCsCtrlReg0, 0x00200400);                                   // 18
  w.write_register(reg::kSpCsObjOffsetReg, 0);
  w.write_register(reg::kSpCsObjStart, 0);
  w.write_register(reg::kSpCsLengthReg, n);
  w.write_register(reg::kSpModeControl, 0x18);                                        // 19
  uint32_t load[2 + kFixupShaderDwords] = {0x00340000u | (n << 22), 0};               // 20: CP_LOAD_STATE, 2 + 224 dwords
  power_on_fixup_shader(ArrayView<uint32_t>(load + 2, kFixupShaderDwords));
  w.packet(adreno_cs::op::kCpLoadState, ArrayView<const uint32_t>(load, 2 + kFixupShaderDwords));
  w.packet(adreno_cs::op::kCpRunOpencl, {0});                                         // 21: CP_EXEC_CL
  w.wait_for_idle();                                                                   // 22
}

}  // namespace hardware::adreno_a4xx
