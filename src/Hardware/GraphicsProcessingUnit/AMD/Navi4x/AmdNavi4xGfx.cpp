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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t mask_of(uint32_t bits) { return bits >= 32 ? ~uint32_t{0} : (uint32_t{1} << bits) - 1; }

}  // namespace

bool wait_autoload_complete(AmdNavi4xMmio& mmio, uint64_t timeout_us) {
  if (!mmio.poll(reg::kCpStat, 0xFFFFFFFFu, 0, timeout_us)) [[unlikely]] return false;
  const uint32_t done = reg::kRlcRlcsBootloadStatus_BootloadComplete.mask();
  return mmio.poll(reg::kRlcRlcsBootloadStatus, done, done, timeout_us);
}

uint32_t apply_golden(AmdNavi4xMmio& mmio, const GoldenContext& context) {
  if (context.emulation || context.virtual_function) return 0;
  uint32_t written = 0;
  for (const GoldenEntry& entry : kGoldenEntries) {
    if (entry.revision0_only && context.silicon_revision != 0) continue;
    (void)mmio.update(entry.reg, entry.mask, entry.value);
    ++written;
  }
  return written;
}

AddrConfig decode_addr_config(uint32_t v) {
  AddrConfig c;
  c.pipes = 1u << reg::kGbAddrConfig_NumPipes.take(v);
  c.packers = 1u << reg::kGbAddrConfig_NumPkrs.take(v);
  c.pipe_interleave_bytes = 256u << reg::kGbAddrConfig_PipeInterleaveSize.take(v);
  c.max_compressed_frags = 1u << reg::kGbAddrConfig_MaxCompressedFrags.take(v);
  c.rb_per_se = 1u << reg::kGbAddrConfig_NumRbPerSe.take(v);
  // NUM_SHADER_ENGINES is 4 bits; a shift of 32 or more is undefined, so it saturates at bit 31.
  const uint32_t se = reg::kGbAddrConfig_NumShaderEngines.take(v);
  c.shader_engines = 1u << (se < 31 ? se : 31);
  return c;
}

bool read_topology(AmdNavi4xMmio& mmio, GfxIndex& index, const TopologyLimits& limits, Topology* out) {
  const uint32_t ses = limits.shader_engines, sas = limits.arrays_per_engine;
  if (ses == 0 || sas == 0 || ses > kMaxShaderEngines || sas > kMaxArraysPerEngine) [[unlikely]] return false;
  const uint32_t arrays = ses * sas;
  const uint32_t rbs = ses * limits.rb_per_engine;
  if (rbs == 0 || rbs > 32 || limits.rb_per_engine % sas != 0) [[unlikely]] return false;
  if (limits.max_cu_per_array == 0 || limits.max_cu_per_array > 32 || (limits.max_cu_per_array & 1u)) [[unlikely]] return false;

  Topology t;
  const uint32_t sa_disabled = reg::kGrbmCcGcSaUnitDisable_SaDisable.take(mmio.read(reg::kGrbmCcGcSaUnitDisable)) |
                               reg::kGrbmGcUserSaUnitDisable_SaDisable.take(mmio.read(reg::kGrbmGcUserSaUnitDisable));
  t.active_arrays = ~sa_disabled & mask_of(arrays);

  const uint32_t rb_disabled = reg::kCcRbBackendDisable_BackendDisable.take(mmio.read(reg::kCcRbBackendDisable)) |
                               reg::kGcUserRbBackendDisable_BackendDisable.take(mmio.read(reg::kGcUserRbBackendDisable));
  const uint32_t global = ~rb_disabled & mask_of(rbs);
  const uint32_t per_array = limits.rb_per_engine / sas;
  uint32_t owned = 0;
  for (uint32_t i = 0; i < arrays; ++i) {
    owned |= (0u - ((t.active_arrays >> i) & 1u)) & (mask_of(per_array) << (i * per_array));
  }
  t.rb_mask = owned & global;
  t.rb_count = static_cast<uint32_t>(__builtin_popcount(t.rb_mask));

  const uint32_t wgps = limits.max_cu_per_array / 2;
  {
    GfxIndex::Selection selection(index, 0, 0, GfxIndex::kBroadcast);
    for (uint32_t se = 0; se < ses; ++se) {
      for (uint32_t sa = 0; sa < sas; ++sa) {
        if (((t.active_arrays >> (se * sas + sa)) & 1u) == 0) continue;
        selection.reselect(se, sa, GfxIndex::kBroadcast);
        const uint32_t inactive = reg::kCcGcShaderArrayConfig_InactiveWgps.take(mmio.read(reg::kCcGcShaderArrayConfig)) |
                                  reg::kGcUserShaderArrayConfig_InactiveWgps.take(mmio.read(reg::kGcUserShaderArrayConfig));
        const uint32_t active = ~inactive & mask_of(wgps);
        uint32_t cus = 0;
        for (uint32_t w = 0; w < wgps; ++w) cus |= ((active >> w) & 1u) * (3u << (2 * w));
        t.cu_bitmap[se][sa] = cus;
        t.cu_count += static_cast<uint32_t>(__builtin_popcount(cus));
      }
    }
  }
  *out = t;
  return true;
}

void program_rs64_start(AmdNavi4xMmio& mmio, GrbmBanks& banks, Rs64Engine engine, uint64_t start, uint32_t mec_pipes) {
  const StartAddress value = rs64_start_registers(start);
  const bool mec = engine == Rs64Engine::kMec;
  const uint32_t me = mec ? 1 : 0;
  const uint32_t pipes = mec ? (mec_pipes > 4 ? 4 : mec_pipes) : 2;
  const reg::Reg lo = engine == Rs64Engine::kPfp ? reg::kCpPfpPrgrmCntrStart : engine == Rs64Engine::kMe ? reg::kCpMePrgrmCntrStart
                                                                                                        : reg::kCpMecRs64PrgrmCntrStart;
  const reg::Reg hi = engine == Rs64Engine::kPfp ? reg::kCpPfpPrgrmCntrStartHi
                      : engine == Rs64Engine::kMe ? reg::kCpMePrgrmCntrStartHi
                                                  : reg::kCpMecRs64PrgrmCntrStartHi;
  {
    GrbmBanks::Selection selection(banks, me, 0, 0, 0);
    for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
      selection.reselect(me, pipe, 0, 0);
      mmio.write(lo, value.lo_register);
      mmio.write(hi, value.hi_register);
    }
  }
  // The reset pulse: set the pipes' reset bits, write; clear them, write.
  uint32_t resets = 0;
  reg::Reg cntl = reg::kCpMeCntl;
  if (engine == Rs64Engine::kPfp) {
    resets = reg::kCpMeCntl_PfpPipe0Reset.mask() | reg::kCpMeCntl_PfpPipe1Reset.mask();
  } else if (engine == Rs64Engine::kMe) {
    resets = reg::kCpMeCntl_MePipe0Reset.mask() | reg::kCpMeCntl_MePipe1Reset.mask();
  } else {
    cntl = reg::kCpMecRs64Cntl;
    for (uint32_t pipe = 0; pipe < pipes; ++pipe) resets |= reg::kCpMecRs64Cntl_MecPipe0Reset.mask() << pipe;
  }
  const uint32_t current = mmio.read(cntl);
  mmio.write(cntl, current | resets);
  mmio.write(cntl, current & ~resets);
}

uint32_t sh_mem_config_value() {
  return reg::kShMemConfig_AddressMode.place(kShMemAddressMode64) | reg::kShMemConfig_AlignmentMode.place(kShMemAlignmentUnaligned) |
         reg::kShMemConfig_InitialInstPrefetch.place(3);
}

void program_sh_mem(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t first_compute_vmid) {
  const uint32_t config = sh_mem_config_value();
  const uint32_t bases = reg::kShMemBases_PrivateBase.place(0x1000) | reg::kShMemBases_SharedBase.place(0x2000);
  const uint32_t compute_bases = reg::kShMemBases_SharedBase.place(1) | reg::kShMemBases_PrivateBase.place(2);
  GrbmBanks::Selection selection(banks, 0, 0, 0, 0);
  for (uint32_t vmid = 0; vmid < kGcLimits.vmids; ++vmid) {
    selection.reselect(0, 0, 0, vmid);
    mmio.write(reg::kShMemConfig, config);
    if (vmid != 0) mmio.write(reg::kShMemBases, bases);
  }
  for (uint32_t vmid = first_compute_vmid; vmid < kGcLimits.vmids; ++vmid) {
    if (vmid == 0) continue;   // VMID 0 is the kernel context
    selection.reselect(0, 0, 0, vmid);
    mmio.write(reg::kShMemConfig, config);
    mmio.write(reg::kShMemBases, compute_bases);
    (void)mmio.write_field(reg::kSpiGdbgPerVmidCntl, reg::kSpiGdbgPerVmidCntl_TrapEn, 1);
  }
}

void program_gfx_constants(AmdNavi4xMmio& mmio, bool virtual_function, bool single_gfx_pipe) {
  if (!virtual_function) (void)mmio.write_field(kGrbmCntl, kGrbmCntl_ReadTimeout, kGrbmReadTimeout);
  if (single_gfx_pipe) (void)mmio.write_field(kDbRingControl, kDbRingControl_CounterControl, 1);
}

void rlc_stop(AmdNavi4xMmio& mmio) { (void)mmio.write_field(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32, 0); }

void rlc_prepare(AmdNavi4xMmio& mmio) {
  rlc_stop(mmio);
  mmio.write(reg::kRlcCgcgCglsCtrl, 0);
  mmio.write(reg::kRlcPgCntl, 0);
}

bool rlc_program_csib(AmdNavi4xMmio& mmio, uint64_t gpu_address, uint32_t bytes) {
  if ((gpu_address & 3u) != 0 || bytes == 0 || (gpu_address >> 48) != 0) [[unlikely]] return false;
  mmio.write(reg::kRlcCsibAddrHi, static_cast<uint32_t>(gpu_address >> 32));
  mmio.write(reg::kRlcCsibAddrLo, static_cast<uint32_t>(gpu_address) & ~3u);
  mmio.write(reg::kRlcCsibLength, bytes);
  return true;
}

void rlc_enable_srm(AmdNavi4xMmio& mmio) {
  const uint32_t bits = reg::kRlcSrmCntl_AutoIncrAddr.mask() | reg::kRlcSrmCntl_SrmEnable.mask();
  (void)mmio.update(reg::kRlcSrmCntl, bits, bits);
}

void rlc_start(AmdNavi4xMmio& mmio, bool gfxoff_used) {
  if (!gfxoff_used) (void)mmio.write_field(reg::kRlcPgCntl, reg::kRlcPgCntl_SmuHandshakeDisable, 1);
  (void)mmio.write_field(reg::kRlcCntl, reg::kRlcCntl_RlcEnableF32, 1);
  mmio.delay_us(50);
}

void rlc_soft_reset(AmdNavi4xMmio& mmio) {
  (void)mmio.write_field(reg::kGrbmSoftReset, reg::kGrbmSoftReset_SoftResetRlc, 1);
  mmio.delay_us(50);
  (void)mmio.write_field(reg::kGrbmSoftReset, reg::kGrbmSoftReset_SoftResetRlc, 0);
  mmio.delay_us(50);
}

void set_kiq(AmdNavi4xMmio& mmio, uint32_t me, uint32_t pipe, uint32_t queue) {
  const uint32_t old = mmio.read(reg::kRlcCpSchedulers);
  mmio.write(reg::kRlcCpSchedulers, cp_schedulers_value(old, me, pipe, queue));
}

CpDoorbellRanges cp_doorbell_ranges() {
  return CpDoorbellRanges{doorbell::byte_range_value(doorbell::kGfxRing0), doorbell::byte_range_value(doorbell::kGfxUserQueueLast),
                          doorbell::byte_range_value(doorbell::kKiq), doorbell::byte_range_value(doorbell::kComputeUserQueueLast)};
}

void program_cp_doorbell_ranges(AmdNavi4xMmio& mmio) {
  const CpDoorbellRanges r = cp_doorbell_ranges();
  mmio.write(reg::kCpRbDoorbellRangeLower, r.rb_lower);
  mmio.write(reg::kCpRbDoorbellRangeUpper, r.rb_upper);
  mmio.write(reg::kCpMecDoorbellRangeLower, r.mec_lower);
  mmio.write(reg::kCpMecDoorbellRangeUpper, r.mec_upper);
}

void set_gui_idle_interrupts(AmdNavi4xMmio& mmio, bool enable) {
  const uint32_t bits = reg::kCpIntCntlRing0_CntxBusyIntEnable.mask() | reg::kCpIntCntlRing0_CntxEmptyIntEnable.mask() |
                        reg::kCpIntCntlRing0_CmpBusyIntEnable.mask() | reg::kCpIntCntlRing0_GfxIdleIntEnable.mask();
  (void)mmio.update(reg::kCpIntCntlRing0, bits, enable ? bits : 0);
}

bool gfx_unhalt(AmdNavi4xMmio& mmio) {
  const uint32_t halts = reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask();
  (void)mmio.update(reg::kCpMeCntl, halts, 0);
  return mmio.poll(reg::kCpStat, 0xFFFFFFFFu, 0);
}

void gfx_halt(AmdNavi4xMmio& mmio) {
  const uint32_t halts = reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask();
  (void)mmio.update(reg::kCpMeCntl, halts, halts);
}

namespace {
constexpr uint32_t kMecResets = reg::kCpMecRs64Cntl_MecPipe0Reset.mask() | reg::kCpMecRs64Cntl_MecPipe1Reset.mask() |
                                reg::kCpMecRs64Cntl_MecPipe2Reset.mask() | reg::kCpMecRs64Cntl_MecPipe3Reset.mask();
constexpr uint32_t kMecActive = reg::kCpMecRs64Cntl_MecPipe0Active.mask() | reg::kCpMecRs64Cntl_MecPipe1Active.mask() |
                                reg::kCpMecRs64Cntl_MecPipe2Active.mask() | reg::kCpMecRs64Cntl_MecPipe3Active.mask();
constexpr uint32_t kMecControl = kMecResets | kMecActive | reg::kCpMecRs64Cntl_MecInvalidateIcache.mask() | reg::kCpMecRs64Cntl_MecHalt.mask();
}  // namespace

void mec_unhalt(AmdNavi4xMmio& mmio) {
  (void)mmio.update(reg::kCpMecRs64Cntl, kMecControl, kMecActive);
  mmio.delay_us(50);
}

void mec_halt(AmdNavi4xMmio& mmio) {
  (void)mmio.update(reg::kCpMecRs64Cntl, kMecControl,
                    kMecResets | reg::kCpMecRs64Cntl_MecInvalidateIcache.mask() | reg::kCpMecRs64Cntl_MecHalt.mask());
}

void program_cp_constants(AmdNavi4xMmio& mmio, uint32_t hw_contexts) {
  mmio.write(reg::kCpMaxContext, reg::kCpMaxContext_MaxContext.place(hw_contexts - 1));
  mmio.write(reg::kCpDeviceId, reg::kCpDeviceId_DeviceId.place(1));
}

void set_cp_fault_interrupts(AmdNavi4xMmio& mmio, bool enable) {
  const uint32_t bits = reg::kCpIntCntlRing0_PrivRegIntEnable.mask() | reg::kCpIntCntlRing0_PrivInstrIntEnable.mask() |
                        reg::kCpIntCntlRing0_OpcodeErrorIntEnable.mask() | reg::kCpIntCntlRing0_TimeStampIntEnable.mask();
  (void)mmio.update(reg::kCpIntCntlRing0, bits, enable ? bits : 0);
}

void disable_gpa_mode(AmdNavi4xMmio& mmio) {
  (void)mmio.update(reg::kCpcPspDebug, reg::kCpcPspDebug_GpaOverride.mask(), reg::kCpcPspDebug_GpaOverride.mask());
  (void)mmio.update(reg::kCpgPspDebug, reg::kCpgPspDebug_GpaOverride.mask(), reg::kCpgPspDebug_GpaOverride.mask());
}

bool set_gfx_clock_gating(AmdNavi4xMmio& mmio, RlcSafeMode& safe_mode, bool enable) {
  if (!safe_mode.enter()) [[unlikely]] return false;
  const uint32_t enables = reg::kRlcCgcgCglsCtrl_CgcgEn.mask() | reg::kRlcCgcgCglsCtrl_CglsEn.mask();
  if (enable) {
    (void)mmio.update(reg::kRlcCgttMgcgOverride, kCgOverrideBits, 0);
    const uint32_t mask = reg::kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold.mask() | reg::kRlcCgcgCglsCtrl_CglsRepCompansatDelay.mask() | enables;
    const uint32_t value = reg::kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold.place(0x36) | reg::kRlcCgcgCglsCtrl_CglsRepCompansatDelay.place(0xF) | enables;
    (void)mmio.update(reg::kRlcCgcgCglsCtrl, mask, value);
    (void)mmio.update(reg::kRlcCgcgCglsCtrl3d, mask, value);   // (the 3D register has the same field layout)
    const uint32_t poll = reg::kCpRbWptrPollCntl_PollFrequency.mask() | reg::kCpRbWptrPollCntl_IdlePollCount.mask();
    (void)mmio.update(reg::kCpRbWptrPollCntl, poll,
                      reg::kCpRbWptrPollCntl_PollFrequency.place(0x100) | reg::kCpRbWptrPollCntl_IdlePollCount.place(0x90));
    const uint32_t idle = reg::kCpIntCntl_CntxBusyIntEnable.mask() | reg::kCpIntCntl_CntxEmptyIntEnable.mask() |
                          reg::kCpIntCntl_CmpBusyIntEnable.mask() | reg::kCpIntCntl_GfxIdleIntEnable.mask();
    (void)mmio.update(reg::kCpIntCntl, idle, idle);
    (void)mmio.write_field(reg::kSdma0RlcCgcgCtrl, reg::kSdma0RlcCgcgCtrl_CgcgIntEnable, 1);
    (void)mmio.write_field(reg::kSdma1RlcCgcgCtrl, reg::kSdma1RlcCgcgCtrl_CgcgIntEnable, 1);
  } else {
    (void)mmio.update(reg::kRlcCgttMgcgOverride, kCgOverrideBits, kCgOverrideBits);
    (void)mmio.update(reg::kRlcCgcgCglsCtrl, enables, 0);
    (void)mmio.update(reg::kRlcCgcgCglsCtrl3d, enables, 0);
  }
  safe_mode.leave();
  return true;
}

}  // namespace hardware::amd_navi4x
