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

// Compute dispatch of the A4xx; see AdrenoA4xxCompute.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Compute".
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;

namespace {

constexpr uint32_t kSpCtrlCompute = 0x00860010u;     // Mesa's compute value (fields unnamed)
constexpr uint32_t kHlsqControl0Unknown = 0x1a0u;    // bits Mesa sets with SINGLECONTEXT (meaning unknown)
constexpr uint32_t kConstIdLimit = 1u << 12;         // the 12-bit *CONSTID fields

void reject(StreamWriter& out) { out.reject(WriterError::BadArgument); }

bool valid_local(const uint32_t (&local)[3], uint32_t dimensions) {
  bool ok = dimensions - 1 < 3;
  for (uint32_t size : local) ok &= size - 1 < kMaxLocalSize;
  return ok;
}

uint32_t ndrange0(const uint32_t (&local)[3], uint32_t dimensions) {
  return reg::kHlsqClNdrange0_Kerneldim.place(dimensions) | reg::kHlsqClNdrange0_Localsizex.place(local[0] - 1) |
         reg::kHlsqClNdrange0_Localsizey.place(local[1] - 1) | reg::kHlsqClNdrange0_Localsizez.place(local[2] - 1);
}

}  // namespace

void emit_compute_program(StreamWriter& out, const ComputeProgram& p) {
  if (!out.ok()) [[unlikely]] return;
  const bool ids_fit = p.workgroup_id_const < kConstIdLimit && p.work_dim_const < kConstIdLimit && p.local_size_const < kConstIdLimit &&
                       p.num_groups_const < kConstIdLimit && p.base_group_const < kConstIdLimit && p.local_id_regid <= 0xff;
  const uint32_t const_units = (p.constlen + kConstantUnitVec4 - 1) / kConstantUnitVec4;
  if (p.address == 0 || (p.address & (kShaderUnitBytes - 1)) != 0 || p.units == 0 || p.half_footprint > 63 || p.full_footprint > 63 ||
      const_units > 0xff || !ids_fit) [[unlikely]]
    return reject(out);
  if ((p.private_per_item & 511) != 0 || (p.private_per_item >> 9) > 0xff || (p.private_bytes & 1023) != 0 || (p.private_bytes >> 10) >= (1u << 18) ||
      ((p.private_per_item != 0) != (p.private_address != 0))) [[unlikely]]
    return reject(out);
  namespace ts = enums::a3xx_threadsize;
  // Steps 1-4.
  out.write_register(reg::kSpSpCtrlReg, kSpCtrlCompute);
  out.write_register(reg::kHlsqControl0Reg, reg::kHlsqControl0Reg_Fsthreadsize.place(ts::kTwoQuads) | reg::kHlsqControl0Reg_Singlecontext.place(1) |
                                                kHlsqControl0Unknown);
  out.write_register(reg::kSpCsCtrlReg0, reg::kSpCsCtrlReg0_Threadsize.place(p.four_quads ? ts::kFourQuads : ts::kTwoQuads) |
                                             reg::kSpCsCtrlReg0_Superthreadmode.place(1) | reg::kSpCsCtrlReg0_Halfregfootprint.place(p.half_footprint) |
                                             reg::kSpCsCtrlReg0_Fullregfootprint.place(p.full_footprint));
  out.write_register(reg::kHlsqUpdateControl, 0x38);
  // Step 5: INSTRLENGTH is always 1 (Mesa and the minimal compute tool).
  out.write_register(reg::kHlsqCsControlReg, reg::kHlsqCsControlReg_Constobjectoffset.place(0) | reg::kHlsqCsControlReg_Shaderobjoffset.place(0) |
                                                 reg::kHlsqCsControlReg_Enabled.place(1) | reg::kHlsqCsControlReg_Instrlength.place(1) |
                                                 reg::kHlsqCsControlReg_SsboEnable.place(p.uses_storage ? 1 : 0) |
                                                 reg::kHlsqCsControlReg_Constlength.place(const_units));
  // Step 6: HLSQ_CL_CONTROL_0, _1 and KERNEL_CONST are consecutive; WG_OFFSET is apart.
  const uint32_t cl[3] = {
      reg::kHlsqClControl0_Wgidconstid.place(p.workgroup_id_const) | reg::kHlsqClControl0_Kerneldimconstid.place(p.work_dim_const) |
          reg::kHlsqClControl0_Localidregid.place(p.local_id_regid),
      reg::kHlsqClControl1_Unk0constid.place(p.base_group_const) | reg::kHlsqClControl1_Workgroupsizeconstid.place(p.local_size_const),
      reg::kHlsqClKernelConst_Unk0constid.place(p.base_group_const) | reg::kHlsqClKernelConst_Numwgconstid.place(p.num_groups_const),
  };
  out.write_registers(reg::kHlsqClControl0, ArrayView<const uint32_t>(cl, 3));
  out.write_register(reg::kHlsqClWgOffset, reg::kHlsqClWgOffset_Unk0constid.place(p.base_group_const));
  // Step 7.
  out.write_register(reg::kHlsqModeControl, 3);
  out.write_register(reg::kHlsqUpdateControl, 0);
  // Step 8.
  out.write_register(reg::kSpCsObjStart, p.address);
  out.write_register(reg::kSpCsLengthReg, p.units);
  const uint32_t pvt[3] = {
      reg::kSpCsPvtMemParam_Memsizeperitem.place(p.private_per_item >> reg::kSpCsPvtMemParam_MemsizeperitemShift),
      p.private_address,
      reg::kSpCsPvtMemSize_Totalpvtmemsize.place(p.private_bytes >> reg::kSpCsPvtMemSize_TotalpvtmemsizeShift),
  };
  out.write_registers(reg::kSpCsPvtMemParam, ArrayView<const uint32_t>(pvt, 3));
  // Step 9.
  if (p.units <= kMaxComputeInlineUnits) emit_shader_load(out, Stage::Compute, p.address, p.units);
}

void emit_dispatch(StreamWriter& out, const Dispatch& d) {
  if (!out.ok()) [[unlikely]] return;
  if (!valid_local(d.local, d.dimensions)) [[unlikely]] return reject(out);
  uint32_t global[3];
  for (uint32_t i = 0; i < 3; ++i) {
    if (__builtin_mul_overflow(d.local[i], d.groups[i], &global[i])) [[unlikely]] return reject(out);
  }
  // No work: nothing to launch.
  if (d.groups[0] == 0 || d.groups[1] == 0 || d.groups[2] == 0) return;
  const uint32_t ndrange[7] = {ndrange0(d.local, d.dimensions), global[0], 0, global[1], 0, global[2], 0};
  out.write_registers(reg::kHlsqClNdrange0, ArrayView<const uint32_t>(ndrange, 7));
  adreno_cs::exec_cs(out, d.groups[0], d.groups[1], d.groups[2]);
}

void emit_dispatch_indirect(StreamWriter& out, const uint32_t (&local)[3], uint32_t dimensions, uint32_t arguments) {
  if (!out.ok()) [[unlikely]] return;
  if (!valid_local(local, dimensions) || arguments == 0 || (arguments & 3) != 0) [[unlikely]] return reject(out);
  out.write_register(reg::kHlsqClNdrange0, ndrange0(local, dimensions));
  out.event_write(adreno_cs::event::kCacheFlush);
  out.wait_for_idle();
  const uint32_t sizes = ((local[0] - 1) << 2) | ((local[1] - 1) << 12) | ((local[2] - 1) << 22);
  out.packet(adreno_cs::op::kCpExecCsIndirect, {0, arguments, sizes});
}

}  // namespace hardware::adreno_a4xx
