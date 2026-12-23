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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd.hpp"

namespace hardware::amd_video {

namespace {

// UVD 3.1 and 4.2 share every register the sequences name (4.2 adds UVD_PGFSM_CONFIG); UVD 5.0 and 6.x likewise (6.x adds GP_SCRATCH4
// and the encode rings). The code names the 4.2 and 6.0 registers; these asserts keep the others in step with them.
namespace o = reg::uvd42;
namespace n = reg::uvd60;
constexpr bool same(reg::Reg a, reg::Reg b) { return a.dword == b.dword && a.segment == b.segment && a.indirect == b.indirect; }
static_assert(same(reg::uvd31::kUvdStatus, o::kUvdStatus) && same(reg::uvd31::kUvdCgcCtrl, o::kUvdCgcCtrl) &&
              same(reg::uvd31::kUvdCgcGate, o::kUvdCgcGate) && same(reg::uvd31::kUvdVcpuCntl, o::kUvdVcpuCntl) &&
              same(reg::uvd31::kUvdMastintEn, o::kUvdMastintEn) && same(reg::uvd31::kUvdLmiSwapCntl, o::kUvdLmiSwapCntl) &&
              same(reg::uvd31::kUvdMpSwapCntl, o::kUvdMpSwapCntl) && same(reg::uvd31::kUvdLmiCtrl, o::kUvdLmiCtrl) &&
              same(reg::uvd31::kUvdMpcCntl, o::kUvdMpcCntl) && same(reg::uvd31::kUvdMpcSetMuxa0, o::kUvdMpcSetMuxa0) &&
              same(reg::uvd31::kUvdMpcSetMuxa1, o::kUvdMpcSetMuxa1) && same(reg::uvd31::kUvdMpcSetMuxb0, o::kUvdMpcSetMuxb0) &&
              same(reg::uvd31::kUvdMpcSetMuxb1, o::kUvdMpcSetMuxb1) && same(reg::uvd31::kUvdMpcSetMux, o::kUvdMpcSetMux) &&
              same(reg::uvd31::kUvdMpcSetAlu, o::kUvdMpcSetAlu) && same(reg::uvd31::kUvdLmiCtrl2, o::kUvdLmiCtrl2) &&
              same(reg::uvd31::kUvdSoftReset, o::kUvdSoftReset) && same(reg::uvd31::kUvdRbcRbCntl, o::kUvdRbcRbCntl) &&
              same(reg::uvd31::kUvdRbcRbWptrCntl, o::kUvdRbcRbWptrCntl) && same(reg::uvd31::kUvdLmiExt40Addr, o::kUvdLmiExt40Addr) &&
              same(reg::uvd31::kUvdRbcRbRptr, o::kUvdRbcRbRptr) && same(reg::uvd31::kUvdRbcRbWptr, o::kUvdRbcRbWptr) &&
              same(reg::uvd31::kUvdRbcRbBase, o::kUvdRbcRbBase) && same(reg::uvd31::kUvdLmiStatus, o::kUvdLmiStatus) &&
              same(reg::uvd31::kUvdLmiAddrExt, o::kUvdLmiAddrExt) && same(reg::uvd31::kUvdUdecAddrConfig, o::kUvdUdecAddrConfig) &&
              same(reg::uvd31::kUvdUdecDbAddrConfig, o::kUvdUdecDbAddrConfig) &&
              same(reg::uvd31::kUvdUdecDbwAddrConfig, o::kUvdUdecDbwAddrConfig) &&
              same(reg::uvd31::kUvdVcpuCacheOffset0, o::kUvdVcpuCacheOffset0) &&
              same(reg::uvd31::kUvdVcpuCacheSize2, o::kUvdVcpuCacheSize2));
static_assert(same(reg::uvd50::kUvdStatus, n::kUvdStatus) && same(reg::uvd50::kUvdVcpuCntl, n::kUvdVcpuCntl) &&
              same(reg::uvd50::kUvdMastintEn, n::kUvdMastintEn) && same(reg::uvd50::kUvdLmiCtrl2, n::kUvdLmiCtrl2) &&
              same(reg::uvd50::kUvdSoftReset, n::kUvdSoftReset) && same(reg::uvd50::kUvdLmiCtrl, n::kUvdLmiCtrl) &&
              same(reg::uvd50::kUvdLmiSwapCntl, n::kUvdLmiSwapCntl) && same(reg::uvd50::kUvdMpSwapCntl, n::kUvdMpSwapCntl) &&
              same(reg::uvd50::kUvdMpcSetMuxa0, n::kUvdMpcSetMuxa0) && same(reg::uvd50::kUvdMpcSetMuxa1, n::kUvdMpcSetMuxa1) &&
              same(reg::uvd50::kUvdMpcSetMuxb0, n::kUvdMpcSetMuxb0) && same(reg::uvd50::kUvdMpcSetMuxb1, n::kUvdMpcSetMuxb1) &&
              same(reg::uvd50::kUvdMpcSetAlu, n::kUvdMpcSetAlu) && same(reg::uvd50::kUvdMpcSetMux, n::kUvdMpcSetMux) &&
              same(reg::uvd50::kUvdRbcRbCntl, n::kUvdRbcRbCntl) && same(reg::uvd50::kUvdRbcRbWptrCntl, n::kUvdRbcRbWptrCntl) &&
              same(reg::uvd50::kUvdRbcRbRptrAddr, n::kUvdRbcRbRptrAddr) &&
              same(reg::uvd50::kUvdLmiRbcRb64bitBarLow, n::kUvdLmiRbcRb64bitBarLow) &&
              same(reg::uvd50::kUvdLmiRbcRb64bitBarHigh, n::kUvdLmiRbcRb64bitBarHigh) && same(reg::uvd50::kUvdRbcRbRptr, n::kUvdRbcRbRptr) &&
              same(reg::uvd50::kUvdRbcRbWptr, n::kUvdRbcRbWptr) &&
              same(reg::uvd50::kUvdLmiVcpuCache64bitBarLow, n::kUvdLmiVcpuCache64bitBarLow) &&
              same(reg::uvd50::kUvdLmiVcpuCache64bitBarHigh, n::kUvdLmiVcpuCache64bitBarHigh) &&
              same(reg::uvd50::kUvdVcpuCacheOffset0, n::kUvdVcpuCacheOffset0) && same(reg::uvd50::kUvdVcpuCacheSize2, n::kUvdVcpuCacheSize2) &&
              same(reg::uvd50::kUvdUdecAddrConfig, n::kUvdUdecAddrConfig) && same(reg::uvd50::kUvdPowerStatus, n::kUvdPowerStatus));
// The cache-window registers are consecutive OFFSETn, SIZEn pairs on every version here.
static_assert(o::kUvdVcpuCacheSize0.dword == o::kUvdVcpuCacheOffset0.dword + 1 && o::kUvdVcpuCacheOffset2.dword == o::kUvdVcpuCacheOffset0.dword + 4);
static_assert(n::kUvdVcpuCacheSize0.dword == n::kUvdVcpuCacheOffset0.dword + 1 && n::kUvdVcpuCacheOffset2.dword == n::kUvdVcpuCacheOffset0.dword + 4);

constexpr bool old_model(UvdModel m) { return m == UvdModel::Uvd31 || m == UvdModel::Uvd42; }
constexpr bool vi_model(UvdModel m) { return m == UvdModel::Uvd50 || m == UvdModel::Uvd60; }
constexpr reg::Reg window_offset(reg::Reg offset0, uint32_t i) { return reg::Reg{offset0.dword + 2 * i, offset0.segment, false}; }
constexpr reg::Reg window_size(reg::Reg offset0, uint32_t i) { return reg::Reg{offset0.dword + 2 * i + 1, offset0.segment, false}; }

constexpr uint32_t kSoftLmi = o::kUvdSoftReset_LmiSoftReset.mask(), kSoftVcpu = o::kUvdSoftReset_VcpuSoftReset.mask(),
                   kSoftLmiUmc = o::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kSoftAll = n::kUvdSoftReset_LmiSoftReset.mask() | n::kUvdSoftReset_VcpuSoftReset.mask() |
                              n::kUvdSoftReset_LbsiSoftReset.mask() | n::kUvdSoftReset_RbcSoftReset.mask() |
                              n::kUvdSoftReset_CsmSoftReset.mask() | n::kUvdSoftReset_CxwSoftReset.mask() |
                              n::kUvdSoftReset_TapSoftReset.mask() | n::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kVcpuClkEn = o::kUvdVcpuCntl_ClkEn.mask();
constexpr uint32_t kStallArbUmc = o::kUvdLmiCtrl2_StallArbUmc.mask();
constexpr uint32_t kStatusBusy = 4;                         // UVD_STATUS: set by the driver while it starts the engine
constexpr uint32_t kStatusRunning = 2;                      // UVD_STATUS: the firmware reports it is running
constexpr uint32_t kViLmiCtrl = n::kUvdLmiCtrl_WriteCleanTimer.place(0x40) | n::kUvdLmiCtrl_WriteCleanTimerEn.mask() |
                                n::kUvdLmiCtrl_DataCoherencyEn.mask() | n::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() |
                                n::kUvdLmiCtrl_ReqMode.mask() | n::kUvdLmiCtrl_DisableOnFwvFail.mask();
// 0x302340. UVD 3.1/4.2 write the literal 0x203108 instead (7.2 step 8), whose bits are not the field list the document gives beside it
// (it decodes as WRITE_CLEAN_TIMER 8, WRITE_CLEAN_TIMER_EN, MASK_MC_URGENT, DATA_COHERENCY_EN, VCPU_DATA_COHERENCY_EN); the literal is
// written there, as the document's value (status file, open gaps).
static_assert(kViLmiCtrl == 0x302340u);
constexpr uint32_t kRbNoFetch = n::kUvdRbcRbCntl_RbNoFetch.mask();
constexpr uint32_t kRbBlksz1 = n::kUvdRbcRbCntl_RbBlksz.place(1);

constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBootPollUs = 10'000, kVcpuPulseUs = 10'000;
constexpr uint32_t kStopReads = 1000, kStopReadUs = 1000;     // 10 x 100 polls 1 ms apart
constexpr uint32_t kKeyReads = 10, kKeyReadUs = 10'000;

}  // namespace

UvdBootClocks uvd_boot_clocks(UvdModel model) {
  if (model == UvdModel::Uvd31) return UvdBootClocks{53300, 40000};
  if (model == UvdModel::Uvd42) return UvdBootClocks{10000, 10000};
  return UvdBootClocks{};
}

EngineStatus AmdVideoUvd::check(const AmdVideoUvdConfig& c) const {
  if (!old_model(c.model) && !vi_model(c.model)) [[unlikely]] return EngineStatus::Unsupported;
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order) || (c.ring & 63) != 0 || c.ring > UINT64_MAX - c.ring_bytes) [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  if (c.layout.buffer_bytes == 0 || c.layout.max_sessions == 0) [[unlikely]] return EngineStatus::BadConfig;
  if (old_model(c.model)) {
    // 40-bit addresses; the VCPU buffer and the ring each inside one 256 MB segment (9.1).
    if (!uvd_segment_ok(c.vcpu_buffer, c.layout.buffer_bytes) || !uvd_segment_ok(c.ring, c.ring_bytes)) [[unlikely]] {
      return EngineStatus::BadConfig;
    }
    // The absolute window registers must match the buffer they were computed for.
    if (c.layout.window[0].offset_register != static_cast<uint32_t>((c.vcpu_buffer + c.layout.window[0].offset) >> 3)) [[unlikely]] {
      return EngineStatus::BadConfig;
    }
    if (c.encode_rings != 0) [[unlikely]] return EngineStatus::BadConfig;
  } else {
    if (c.encode_rings > 2 || (c.encode_rings != 0 && c.model != UvdModel::Uvd60)) [[unlikely]] return EngineStatus::BadConfig;
    for (uint32_t i = 0; i < c.encode_rings; ++i) {
      const AmdVideoUvdConfig::EncodeRing& e = c.encode[i];
      if (e.bytes < 64 || (e.bytes & 15) != 0 || (e.address & 63) != 0 || e.wptr >= e.bytes / 4) [[unlikely]] return EngineStatus::BadConfig;
    }
  }
  return EngineStatus::Ok;
}

EngineStatus AmdVideoUvd::finish() {
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoUvd::hw_init(const AmdVideoUvdConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  regs_.clear_fault();
  if (c.model == UvdModel::Uvd31) {
    const uint32_t fw_start = regs_.read(reg::uvd31::kUvdFwStart);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if (fw_start == 0) {
      EngineStatus status = mc_resume(c);
      if (status != EngineStatus::Ok) [[unlikely]] return status;
      status = validate_key(c.key_select);
      if (status != EngineStatus::Ok) [[unlikely]] return status;
    }
  }
  return start(c);
}

EngineStatus AmdVideoUvd::mc_resume(const AmdVideoUvdConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  if (old_model(c.model)) {
    for (uint32_t i = 0; i < 3; ++i) {
      regs_.write(window_offset(o::kUvdVcpuCacheOffset0, i), c.layout.window[i].offset_register);
      regs_.write(window_size(o::kUvdVcpuCacheOffset0, i), c.layout.window[i].size_register);
    }
    // Bits 31:28 of the VCPU buffer in the VCPU's two address-extension nibbles, bits 39:32 through EXT40 index 9 (9.1).
    const uint32_t nibble = uvd_addr_ext_nibble(c.vcpu_buffer);
    regs_.write(o::kUvdLmiAddrExt, o::kUvdLmiAddrExt_VcpuAddrExt.place(nibble) | o::kUvdLmiAddrExt_VcpuVmAddrExt.place(nibble));
    regs_.write(o::kUvdLmiExt40Addr, uvd_ext40(c.vcpu_buffer, kExt40IndexVcpu));
    regs_.write(o::kUvdUdecAddrConfig, c.gb_addr_config);
    regs_.write(o::kUvdUdecDbAddrConfig, c.gb_addr_config);
    regs_.write(o::kUvdUdecDbwAddrConfig, c.gb_addr_config);
    return finish();
  }
  regs_.write(n::kUvdLmiVcpuCache64bitBarLow, static_cast<uint32_t>(c.vcpu_buffer));
  regs_.write(n::kUvdLmiVcpuCache64bitBarHigh, static_cast<uint32_t>(c.vcpu_buffer >> 32));
  for (uint32_t i = 0; i < 3; ++i) {
    regs_.write(window_offset(n::kUvdVcpuCacheOffset0, i), c.layout.window[i].offset_register);
    regs_.write(window_size(n::kUvdVcpuCacheOffset0, i), c.layout.window[i].size_register);
  }
  regs_.write(n::kUvdUdecAddrConfig, c.gb_addr_config);
  regs_.write(n::kUvdUdecDbAddrConfig, c.gb_addr_config);
  regs_.write(n::kUvdUdecDbwAddrConfig, c.gb_addr_config);
  if (c.model == UvdModel::Uvd60) regs_.write(n::kUvdGpScratch4, c.layout.max_sessions);
  return finish();
}

EngineStatus AmdVideoUvd::validate_key(uint32_t key_select) {
  namespace s = reg::uvd31;
  regs_.write(s::kUvdFwStart, key_select);
  // DONE: up to 10 reads, each after 10 ms.
  uint32_t value = 0;
  bool done = false;
  for (uint32_t i = 0; i < kKeyReads && !done; ++i) {
    time_.delay_us(kKeyReadUs);
    value = regs_.read(s::kUvdFwStatus);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    done = (value & s::kUvdFwStatus_Done.mask()) != 0;
  }
  if (!done) [[unlikely]] return EngineStatus::FirmwareTimeout;
  if ((value & s::kUvdFwStatus_Pass.mask()) == 0) [[unlikely]] return EngineStatus::FirmwareRejected;
  for (uint32_t i = 0; i < kKeyReads; ++i) {
    time_.delay_us(kKeyReadUs);
    value = regs_.read(s::kUvdFwStatus);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if ((value & s::kUvdFwStatus_Busy.mask()) == 0) return EngineStatus::Ok;
  }
  return EngineStatus::FirmwareTimeout;
}

EngineStatus AmdVideoUvd::set_dcm(UvdModel model, bool software) {
  if (!old_model(model)) [[unlikely]] return EngineStatus::Unsupported;
  regs_.clear_bits(o::kUvdCgcGate, o::kUvdCgcGate_Regs.mask());
  uint32_t ctrl = regs_.read(o::kUvdCgcCtrl);
  ctrl |= o::kUvdCgcCtrl_DynClockMode.mask();
  ctrl = (ctrl & ~(o::kUvdCgcCtrl_ClkGateDlyTimer.mask() | o::kUvdCgcCtrl_ClkOffDelay.mask())) | o::kUvdCgcCtrl_ClkGateDlyTimer.place(1) |
         o::kUvdCgcCtrl_ClkOffDelay.place(4);
  uint32_t ctrl2 = 0;
  if (software) {
    ctrl &= ~kUvdCgcGateModeBits;
    ctrl2 = o::kUvdCgcCtrl2_DynOclkRampEn.mask() | o::kUvdCgcCtrl2_DynRclkRampEn.mask() | o::kUvdCgcCtrl2_GaterDivId.place(7);
  } else {
    ctrl |= kUvdCgcGateModeBits;
  }
  regs_.write(o::kUvdCgcCtrl, ctrl);
  platform_.uvd_context_write(kUvdCtxCgcCtrl2, ctrl2);
  return finish();
}

bool AmdVideoUvd::boot_vcpu(reg::Reg status, reg::Reg soft_reset, uint32_t vcpu_reset_bit) {
  for (uint32_t attempt = 0; attempt < kBootAttempts; ++attempt) {
    if (wait_any(regs_, time_, status, kStatusRunning, kBootPolls, kBootPollUs)) return true;
    if (regs_.fault()) [[unlikely]] return false;
    // Not running: pulse the VCPU reset and try again.
    regs_.set_bits(soft_reset, vcpu_reset_bit);
    time_.delay_us(kVcpuPulseUs);
    regs_.clear_bits(soft_reset, vcpu_reset_bit);
    time_.delay_us(kVcpuPulseUs);
  }
  return false;
}

void AmdVideoUvd::abandon(UvdModel model) {
  // A VCPU that never started is left in reset with its clock off and the engine's busy mark cleared, so that nothing runs.
  if (old_model(model)) {
    regs_.write(o::kUvdSoftReset, kSoftLmi | kSoftVcpu | kSoftLmiUmc);
    regs_.clear_bits(o::kUvdVcpuCntl, kVcpuClkEn);
    regs_.write(o::kUvdStatus, 0);
    return;
  }
  regs_.write(n::kUvdSoftReset, kSoftVcpu);
  regs_.write(n::kUvdVcpuCntl, 0);
  regs_.write(n::kUvdStatus, 0);
}

EngineStatus AmdVideoUvd::start(const AmdVideoUvdConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  regs_.clear_fault();
  return old_model(c.model) ? start_31_42(c) : start_50_60(c);
}

EngineStatus AmdVideoUvd::start_31_42(const AmdVideoUvdConfig& c) {
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order)) [[unlikely]] return EngineStatus::BadConfig;
  regs_.set_bits(o::kUvdStatus, kStatusBusy);                                          // 1
  EngineStatus status = set_dcm(c.model, true);                                        // 2
  if (status != EngineStatus::Ok) [[unlikely]] return status;
  regs_.write(o::kUvdCgcGate, 0);                                                      // 3
  platform_.uvd_block_reset(false);                                                    // 4
  time_.delay_us(5000);
  regs_.write(o::kUvdVcpuCntl, kVcpuClkEn);                                            // 5
  regs_.clear_bits(o::kUvdMastintEn, o::kUvdMastintEn_VcpuEn.mask());                  // 6
  regs_.write(o::kUvdLmiSwapCntl, 0);                                                  // 7
  regs_.write(o::kUvdMpSwapCntl, 0);
  regs_.write(o::kUvdLmiCtrl, kUvd31LmiCtrl);                                          // 8
  regs_.set_bits(o::kUvdMpcCntl, 0x10);                                                // 9
  regs_.write(o::kUvdMpcSetMuxa0, kUvdMpcMuxA0);                                       // 10
  regs_.write(o::kUvdMpcSetMuxa1, 0);
  regs_.write(o::kUvdMpcSetMuxb0, kUvdMpcMuxA0);
  regs_.write(o::kUvdMpcSetMuxb1, 0);
  regs_.write(o::kUvdMpcSetAlu, 0);
  regs_.write(o::kUvdMpcSetMux, kUvdMpcMux);
  if (c.model == UvdModel::Uvd42) {                                                    // 11
    status = mc_resume(c);
    if (status != EngineStatus::Ok) [[unlikely]] return status;
  }
  platform_.uvd_context_write(kUvdCtxLmiCacheCtrl, platform_.uvd_context_read(kUvdCtxLmiCacheCtrl) & ~0x10u);   // 12
  regs_.clear_bits(o::kUvdLmiCtrl2, kStallArbUmc);                                     // 13
  regs_.clear_bits(o::kUvdSoftReset, kSoftLmi);                                        // 14
  regs_.clear_bits(o::kUvdSoftReset, kSoftLmiUmc);
  regs_.clear_bits(o::kUvdSoftReset, kSoftVcpu);
  time_.delay_us(10'000);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!boot_vcpu(o::kUvdStatus, o::kUvdSoftReset, kSoftVcpu)) [[unlikely]] {           // 15
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    abandon(c.model);
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(o::kUvdMastintEn, 3u << 1);                                           // 16
  regs_.clear_bits(o::kUvdStatus, kStatusBusy);                                        // 17
  regs_.write(o::kUvdRbcRbCntl, kUvdRbcIdle);                                          // 18
  regs_.write(o::kUvdRbcRbWptrCntl, 0);
  regs_.write(o::kUvdLmiExt40Addr, uvd_ext40(c.ring, kExt40IndexRing));                // 19
  regs_.write(o::kUvdRbcRbRptr, 0);                                                    // 20
  regs_.write(o::kUvdRbcRbWptr, regs_.read(o::kUvdRbcRbRptr));
  regs_.write(o::kUvdRbcRbBase, static_cast<uint32_t>(c.ring));                        // 21
  const uint32_t cntl = regs_.read(o::kUvdRbcRbCntl);                                  // 22
  regs_.write(o::kUvdRbcRbCntl, (cntl & ~0x11F1Fu) | kRbBlksz1 | order);
  return finish();
}

EngineStatus AmdVideoUvd::start_50_60(const AmdVideoUvdConfig& c) {
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order)) [[unlikely]] return EngineStatus::BadConfig;
  if (c.model == UvdModel::Uvd60) regs_.clear_bits(n::kUvdPowerStatus, n::kUvdPowerStatus_UvdPgMode.mask());   // 1
  EngineStatus status = mc_resume(c);                                                  // 2
  if (status != EngineStatus::Ok) [[unlikely]] return status;
  regs_.clear_bits(n::kUvdMastintEn, n::kUvdMastintEn_VcpuEn.mask());                  // 3
  regs_.set_bits(n::kUvdLmiCtrl2, kStallArbUmc);                                       // 4
  time_.delay_us(1000);
  regs_.write(n::kUvdSoftReset, kSoftAll);                                             // 5
  time_.delay_us(5000);
  platform_.uvd_block_reset(false);                                                    // 6
  time_.delay_us(5000);
  regs_.write(n::kUvdLmiCtrl, kViLmiCtrl);                                             // 7
  regs_.write(n::kUvdLmiSwapCntl, 0);                                                  // 8 (little-endian hosts)
  regs_.write(n::kUvdMpSwapCntl, 0);
  regs_.write(n::kUvdMpcSetMuxa0, kUvdMpcMuxA0);                                       // 9
  regs_.write(n::kUvdMpcSetMuxa1, 0);
  regs_.write(n::kUvdMpcSetMuxb0, kUvdMpcMuxA0);
  regs_.write(n::kUvdMpcSetMuxb1, 0);
  regs_.write(n::kUvdMpcSetAlu, 0);
  regs_.write(n::kUvdMpcSetMux, kUvdMpcMux);
  regs_.write(n::kUvdSoftReset, kSoftVcpu);                                            // 10
  time_.delay_us(5000);
  regs_.write(n::kUvdVcpuCntl, kVcpuClkEn);                                            // 11
  regs_.clear_bits(n::kUvdLmiCtrl2, kStallArbUmc);                                     // 12
  regs_.write(n::kUvdSoftReset, 0);                                                    // 13
  time_.delay_us(10'000);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!boot_vcpu(n::kUvdStatus, n::kUvdSoftReset, kSoftVcpu)) [[unlikely]] {           // 14
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    abandon(c.model);
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(n::kUvdMastintEn, n::kUvdMastintEn_VcpuEn.mask() | n::kUvdMastintEn_SysEn.mask());   // 15
  regs_.clear_bits(n::kUvdStatus, 2u << n::kUvdStatus_VcpuReport.shift);               // 16
  regs_.write(n::kUvdRbcRbCntl, order | kRbBlksz1 | kRbNoFetch | n::kUvdRbcRbCntl_RbNoUpdate.mask() |
                                    n::kUvdRbcRbCntl_RbRptrWrEn.mask());               // 17
  regs_.write(n::kUvdRbcRbWptrCntl, 0);                                                // 18
  regs_.write(n::kUvdRbcRbRptrAddr, static_cast<uint32_t>(c.ring >> 32) >> 2);
  regs_.write(n::kUvdLmiRbcRb64bitBarLow, static_cast<uint32_t>(c.ring));              // 19
  regs_.write(n::kUvdLmiRbcRb64bitBarHigh, static_cast<uint32_t>(c.ring >> 32));
  regs_.write(n::kUvdRbcRbRptr, 0);                                                    // 20
  regs_.write(n::kUvdRbcRbWptr, regs_.read(n::kUvdRbcRbRptr));
  regs_.clear_bits(n::kUvdRbcRbCntl, kRbNoFetch);                                      // 21
  if (c.encode_rings > 0) {                                                            // 22
    const AmdVideoUvdConfig::EncodeRing& e = c.encode[0];
    regs_.write(n::kUvdRbRptr, e.wptr);
    regs_.write(n::kUvdRbWptr, e.wptr);
    regs_.write(n::kUvdRbBaseLo, static_cast<uint32_t>(e.address));
    regs_.write(n::kUvdRbBaseHi, static_cast<uint32_t>(e.address >> 32));
    regs_.write(n::kUvdRbSize, e.bytes / 4);
  }
  if (c.encode_rings > 1) {
    const AmdVideoUvdConfig::EncodeRing& e = c.encode[1];
    regs_.write(n::kUvdRbRptr2, e.wptr);
    regs_.write(n::kUvdRbWptr2, e.wptr);
    regs_.write(n::kUvdRbBaseLo2, static_cast<uint32_t>(e.address));
    regs_.write(n::kUvdRbBaseHi2, static_cast<uint32_t>(e.address >> 32));
    regs_.write(n::kUvdRbSize2, e.bytes / 4);
  }
  return finish();
}

EngineStatus AmdVideoUvd::stop(UvdModel model) {
  regs_.clear_fault();
  if (old_model(model)) {
    regs_.write(o::kUvdRbcRbCntl, kUvdRbcIdle);
    // The budgets of these waits running out is not an error (7.2): the stop goes on either way.
    (void)wait_any(regs_, time_, o::kUvdStatus, kStatusRunning, kStopReads, kStopReadUs);
    (void)wait_any(regs_, time_, o::kUvdLmiStatus, 0xF, kStopReads, kStopReadUs);
    regs_.set_bits(o::kUvdLmiCtrl2, kStallArbUmc);
    (void)wait_any(regs_, time_, o::kUvdLmiStatus, 0x240, kStopReads, kStopReadUs);
    regs_.write_dword(kUvdUnnamed3D49, regs_.read_dword(kUvdUnnamed3D49) & ~(1u << 2));
    regs_.clear_bits(o::kUvdVcpuCntl, kVcpuClkEn);
    regs_.write(o::kUvdSoftReset, kSoftLmi | kSoftVcpu | kSoftLmiUmc);
    regs_.write(o::kUvdStatus, 0);
    const EngineStatus dcm = set_dcm(model, false);
    if (dcm != EngineStatus::Ok) [[unlikely]] return dcm;
    return finish();
  }
  if (!vi_model(model)) [[unlikely]] return EngineStatus::Unsupported;
  regs_.write(n::kUvdRbcRbCntl, kUvdRbcIdle);
  regs_.set_bits(n::kUvdLmiCtrl2, kStallArbUmc);
  time_.delay_us(1000);
  regs_.write(n::kUvdSoftReset, kSoftVcpu);
  time_.delay_us(5000);
  regs_.write(n::kUvdVcpuCntl, 0);
  regs_.clear_bits(n::kUvdLmiCtrl2, kStallArbUmc);
  regs_.write(n::kUvdStatus, 0);
  return finish();
}

EngineStatus AmdVideoUvd::set_power_gating(UvdModel model, bool gate) {
  if (model != UvdModel::Uvd42) [[unlikely]] return EngineStatus::Unsupported;
  regs_.clear_fault();
  if (platform_.uvd_power_gated() == gate) return EngineStatus::Ok;   // already in the wanted state
  regs_.write(o::kUvdPgfsmConfig, gate ? kUvdPgfsmGate : kUvdPgfsmUngate);
  time_.delay_us(gate ? 20'000 : 30'000);
  return finish();
}

EngineStatus AmdVideoUvd::soft_reset(const AmdVideoUvdConfig& c) {
  if (c.model != UvdModel::Uvd42) [[unlikely]] return EngineStatus::Unsupported;
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  const EngineStatus stopped = stop(c.model);
  if (stopped != EngineStatus::Ok) [[unlikely]] return stopped;
  platform_.uvd_block_reset(true);
  time_.delay_us(5000);
  return start(c);
}

bool uvd_init_ring_packets(DwordWriter& w, UvdModel model) {
  if (!old_model(model) && !vi_model(model)) [[unlikely]] return false;
  // The semaphore registers lie at the same dwords on UVD 3.1 to 6.x.
  static_assert(same(reg::uvd31::kUvdSemaCntl, n::kUvdSemaCntl) && same(reg::uvd31::kUvdSemaTimeoutStatus, n::kUvdSemaTimeoutStatus) &&
                same(reg::uvd42::kUvdSemaWaitFaultTimeoutCntl, reg::uvd50::kUvdSemaWaitFaultTimeoutCntl) &&
                same(reg::uvd31::kUvdSemaWaitFaultTimeoutCntl, n::kUvdSemaWaitFaultTimeoutCntl) &&
                same(reg::uvd31::kUvdSemaWaitIncompleteTimeoutCntl, n::kUvdSemaWaitIncompleteTimeoutCntl) &&
                same(reg::uvd31::kUvdSemaSignalIncompleteTimeoutCntl, n::kUvdSemaSignalIncompleteTimeoutCntl));
  const uint32_t words[] = {packet0(n::kUvdSemaWaitFaultTimeoutCntl.dword),       0xFFFFF,
                            packet0(n::kUvdSemaWaitIncompleteTimeoutCntl.dword),  0xFFFFF,
                            packet0(n::kUvdSemaSignalIncompleteTimeoutCntl.dword), 0xFFFFF,
                            packet0(n::kUvdSemaTimeoutStatus.dword),              8,
                            packet0(n::kUvdSemaCntl.dword),                       3};
  for (const uint32_t word : words) w.put(word);
  return w.ok();
}

}  // namespace hardware::amd_video
