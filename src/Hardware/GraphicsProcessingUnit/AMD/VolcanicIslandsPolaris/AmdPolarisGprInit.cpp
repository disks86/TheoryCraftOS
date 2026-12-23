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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGprInit.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint32_t kComputeShaderEn = 1;   // COMPUTE_DISPATCH_INITIATOR.COMPUTE_SHADER_EN

uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

bool pass_commands(AmdPolarisCommandWriter& w, GprPass pass, uint64_t shader_address) {
  GprPassRegister regs[kGprPassRegisters];
  gpr_pass_registers(pass, regs);
  for (const GprPassRegister& r : regs) {
    if (!pm4_set_register(w, r.index, r.value, true)) [[unlikely]] return false;
  }
  const uint32_t pgm[] = {static_cast<uint32_t>(shader_address >> 8), static_cast<uint32_t>(shader_address >> 40)};
  const uint32_t dispatch[] = {kGprInitGroupsX, 1, 1, kComputeShaderEn};
  return pm4_set_registers(w, reg::kComputePgmLo, ArrayView<const uint32_t>(pgm, 2), true) &&
         pm4_packet(w, pm4::kOpDispatchDirect, ArrayView<const uint32_t>(dispatch, 4), true) &&
         pm4_event_write(w, kEventCsPartialFlush, kEventCsPartialFlushIndex);
}

}  // namespace

const uint32_t kEdcCounters[kEdcCounterCount] = {
    reg::kCpcEdcAtcCnt,    reg::kCpcEdcScratchCnt, reg::kCpcEdcUcodeCnt,   reg::kCpfEdcAtcCnt,      reg::kCpfEdcRoqCnt,
    reg::kCpfEdcTagCnt,    reg::kCpgEdcAtcCnt,     reg::kCpgEdcDmaCnt,     reg::kCpgEdcTagCnt,      reg::kDcEdcCsinvocCnt,
    reg::kDcEdcRestoreCnt, reg::kDcEdcStateCnt,    reg::kGdsEdcCnt,        reg::kGdsEdcGrbmCnt,     reg::kGdsEdcOaDed,
    reg::kSpiEdcCnt,       reg::kSqcAtcEdcGatcl1Cnt, reg::kSqcEdcCnt,      reg::kSqEdcDedCnt,       reg::kSqEdcInfo,
    reg::kSqEdcSecCnt,     reg::kTccEdcCnt,        reg::kTcpAtcEdcGatcl1Cnt, reg::kTcpEdcCnt,       reg::kTdEdcCnt,
};

uint32_t gpr_init_vgpr_shader(ArrayView<uint32_t> out) {
  constexpr uint32_t kWords = kGprInitVgprs + 2;
  if (out.size() < kWords) [[unlikely]] return 0;
  for (uint32_t v = 0; v < kGprInitVgprs; ++v) out[v] = gfx8_v_mov_b32(v, v % kGprInitUserSgprs);
  out[kGprInitVgprs] = kGfx8SWaitcntAll;
  out[kGprInitVgprs + 1] = kGfx8SEndpgm;
  return kWords;
}

uint32_t gpr_init_sgpr_shader(ArrayView<uint32_t> out) {
  constexpr uint32_t kWords = kGprInitSgprs + 2 + 2;
  if (out.size() < kWords) [[unlikely]] return 0;
  // The registers past the user data first, so that the user-data values are still there to copy; then the user-data registers
  // themselves and VCC.
  uint32_t n = 0;
  for (uint32_t s = kGprInitUserSgprs; s < kGprInitSgprs; ++s) out[n++] = gfx8_s_mov_b32(s, s % kGprInitUserSgprs);
  for (uint32_t s = 0; s < kGprInitUserSgprs; ++s) out[n++] = gfx8_s_mov_b32(s, kGprInitUserSgprs + (s + 1) % kGprInitUserSgprs);
  out[n++] = gfx8_s_mov_b32(kGfx8VccLo, 0);
  out[n++] = gfx8_s_mov_b32(kGfx8VccHi, 1);
  out[n++] = kGfx8SWaitcntAll;
  out[n++] = kGfx8SEndpgm;
  return n;
}

void gpr_pass_registers(GprPass pass, GprPassRegister out[kGprPassRegisters]) {
  const bool vgpr = pass == GprPass::Vgpr;
  const uint32_t se0 = vgpr ? 0xFFFFFFFFu : (pass == GprPass::Sgpr1 ? 0x0Fu : 0xF0u);
  uint32_t n = 0;
  out[n++] = {reg::kComputeStaticThreadMgmtSe0, se0};
  out[n++] = {reg::kComputeResourceLimits, kGprInitResourceLimits};
  out[n++] = {reg::kComputeNumThreadX, vgpr ? 256u * 4 : 256u * 5};
  out[n++] = {reg::kComputeNumThreadY, 1};
  out[n++] = {reg::kComputeNumThreadZ, 1};
  out[n++] = {reg::kComputePgmRsrc1, vgpr ? kGprInitVgprRsrc1 : kGprInitSgprRsrc1};
  out[n++] = {reg::kComputePgmRsrc2, kGprInitRsrc2};
  for (uint32_t i = 0; i < kGprInitUserSgprs; ++i) out[n++] = {reg::kComputeUserData0 + i, kGprInitUserDataBase + i};
}

bool build_gpr_init_ib(ArrayView<uint32_t> ib, uint64_t ib_address, GprInitLayout* out) {
  if ((ib_address & (kGprInitShaderAlign - 1)) != 0) [[unlikely]] return false;
  // Commands first; their size does not depend on the addresses, so build them once to learn it.
  uint32_t scratch[256];
  AmdPolarisCommandWriter probe(ArrayView<uint32_t>(scratch, 256));
  constexpr GprPass kPasses[] = {GprPass::Vgpr, GprPass::Sgpr1, GprPass::Sgpr2};
  for (const GprPass pass : kPasses) {
    if (!pass_commands(probe, pass, 0)) [[unlikely]] return false;
  }
  if (!pm4_pad(probe, 0, kPm4IbAlignDwords)) [[unlikely]] return false;
  GprInitLayout layout;
  layout.command_dwords = static_cast<uint32_t>(probe.size());
  layout.vgpr_offset = align_up(layout.command_dwords * 4, kGprInitShaderAlign);
  uint32_t vgpr[kGprInitVgprs + 2], sgpr[kGprInitSgprs + 4];
  const uint32_t vgpr_words = gpr_init_vgpr_shader(ArrayView<uint32_t>(vgpr, kGprInitVgprs + 2));
  const uint32_t sgpr_words = gpr_init_sgpr_shader(ArrayView<uint32_t>(sgpr, kGprInitSgprs + 4));
  layout.sgpr_offset = align_up(layout.vgpr_offset + vgpr_words * 4, kGprInitShaderAlign);
  layout.total_bytes = layout.sgpr_offset + sgpr_words * 4;
  if (ib.size() < layout.total_bytes / 4) [[unlikely]] return false;
  AmdPolarisCommandWriter w(ib);
  const uint64_t vgpr_address = ib_address + layout.vgpr_offset, sgpr_address = ib_address + layout.sgpr_offset;
  if (!pass_commands(w, GprPass::Vgpr, vgpr_address) || !pass_commands(w, GprPass::Sgpr1, sgpr_address) ||
      !pass_commands(w, GprPass::Sgpr2, sgpr_address) || !pm4_pad(w, 0, kPm4IbAlignDwords)) [[unlikely]] {
    return false;
  }
  for (uint64_t i = w.size(); i < layout.total_bytes / 4; ++i) ib[i] = 0;
  for (uint32_t i = 0; i < vgpr_words; ++i) ib[layout.vgpr_offset / 4 + i] = vgpr[i];
  for (uint32_t i = 0; i < sgpr_words; ++i) ib[layout.sgpr_offset / 4 + i] = sgpr[i];
  *out = layout;
  return true;
}

void clear_edc_counters(AmdPolarisAccess& access) {
  for (const uint32_t index : kEdcCounters) (void)access.read(index);
}

const char* gpr_init_status_name(GprInitStatus status) {
  switch (status) {
    case GprInitStatus::Done: return "done";
    case GprInitStatus::NotNeeded: return "not needed";
    case GprInitStatus::Busy: return "compute ring not ready";
    case GprInitStatus::BadArgument: return "bad IB memory";
    case GprInitStatus::Failed: return "GPR initialisation IB failed";
  }
  return "?";
}

GprInitStatus carrizo_gpr_init(AmdPolarisAccess& access, AmdPolarisCpRing& ring, ByteView ib, uint64_t ib_address, uint64_t timeout_us) {
  if (access.info().chip != Chip::Carrizo) return GprInitStatus::NotNeeded;
  if (!ring.running() || ring.kind() != Pm4Ring::Compute) [[unlikely]] return GprInitStatus::Busy;
  if (ib.size() < kGprInitIbBytes || (reinterpret_cast<uintptr_t>(ib.data()) & 3) != 0) [[unlikely]] return GprInitStatus::BadArgument;
  uint32_t words[kGprInitImageDwords];
  GprInitLayout layout;
  if (!build_gpr_init_ib(ArrayView<uint32_t>(words, kGprInitImageDwords), ib_address, &layout)) [[unlikely]] {
    return GprInitStatus::BadArgument;
  }
  for (uint32_t i = 0; i < layout.total_bytes / 4; ++i) store_shared_dword(ib, uint64_t{i} * 4, words[i]);
  driver::dma_clean(ib.first(layout.total_bytes));
  // 1.
  const uint32_t saved = access.read(reg::kGbEdcMode);
  access.write(reg::kGbEdcMode, 0);
  // 3: the IB with a fence.
  uint32_t sequence = 0;
  const uint32_t dwords = layout.command_dwords;
  const CpStatus submitted = ring.submit(
      [&](AmdPolarisCommandWriter& w, uint64_t) { return pm4_indirect_buffer(w, Pm4Ring::Compute, false, ib_address, dwords, 0); }, true,
      &sequence);
  if (submitted != CpStatus::Done || !ring.wait_fence(sequence, timeout_us)) [[unlikely]] {
    access.write(reg::kGbEdcMode, saved);
    return GprInitStatus::Failed;
  }
  // 4: DED_MODE 2, PROP_FED on top of the saved value; DIS_EDC cleared and bit 0 set, as the reference driver writes it.
  access.write(reg::kGbEdcMode, (saved & ~reg::kGbEdcMode_DedMode.mask()) | reg::kGbEdcMode_DedMode.place(2) | reg::kGbEdcMode_PropFed.mask());
  const uint32_t edc = access.read(reg::kCcGcEdcConfig);
  access.write(reg::kCcGcEdcConfig, (edc & ~reg::kCcGcEdcConfig_DisEdc.mask()) | 1u);
  // 5.
  clear_edc_counters(access);
  return GprInitStatus::Done;
}

}  // namespace hardware::amd_polaris
