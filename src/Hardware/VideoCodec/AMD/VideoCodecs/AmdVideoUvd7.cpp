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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd7.hpp"

namespace hardware::amd_video {

namespace {

namespace u = reg::uvd70;

constexpr uint32_t kSoftVcpu = u::kUvdSoftReset_VcpuSoftReset.mask();
constexpr uint32_t kSoftAll = u::kUvdSoftReset_LmiSoftReset.mask() | kSoftVcpu | u::kUvdSoftReset_LbsiSoftReset.mask() |
                              u::kUvdSoftReset_RbcSoftReset.mask() | u::kUvdSoftReset_CsmSoftReset.mask() |
                              u::kUvdSoftReset_CxwSoftReset.mask() | u::kUvdSoftReset_TapSoftReset.mask() |
                              u::kUvdSoftReset_LmiUmcSoftReset.mask();
static_assert(kSoftAll == 0x20EFu);
constexpr uint32_t kLmiCtrl = u::kUvdLmiCtrl_WriteCleanTimer.place(0x40) | u::kUvdLmiCtrl_WriteCleanTimerEn.mask() |
                              u::kUvdLmiCtrl_DataCoherencyEn.mask() | u::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() |
                              u::kUvdLmiCtrl_ReqMode.mask() | 0x00100000u;
static_assert(kLmiCtrl == kUvd7LmiCtrl);
constexpr uint32_t kStallArbUmc = u::kUvdLmiCtrl2_StallArbUmc.mask();
constexpr uint32_t kClkEn = u::kUvdVcpuCntl_ClkEn.mask();
constexpr uint32_t kRbNoFetch = u::kUvdRbcRbCntl_RbNoFetch.mask();
constexpr uint32_t kStatusRunning = 2;                       // UVD_STATUS: the firmware reports it is running
constexpr uint32_t kMpcMuxA0 = 0x040C2040u, kMpcMux = 0x88u;  // Sequences 3 step 5

constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBootPollUs = 10'000, kVcpuPulseUs = 10'000;

bool encode_ring_ok(const AmdVideoUvd7Config::EncodeRing& e) {
  return e.bytes >= 64 && (e.bytes & 15) == 0 && (e.address & 63) == 0 && e.wptr < e.bytes / 4 && e.address <= UINT64_MAX - e.bytes;
}

}  // namespace

bool uvd7_windows(const AmdVideoUvd7Config& c, Uvd7Windows* out) {
  const UvdLayout& l = c.layout;
  if (l.max_sessions != kUvd7Sessions || l.window[0].offset != kFirmwareOffset || l.window[1].bytes != kUvdHeapBytes ||
      l.window[2].bytes != kUvdStackBytes + kUvdSessionBytes * kUvd7Sessions || l.window[0].bytes == 0 || l.window[0].bytes > UINT32_MAX)
      [[unlikely]] {
    return false;
  }
  // With PSP load the buffer holds no firmware: the heap starts at its beginning.
  const uint64_t base = c.psp_load ? 0 : l.window[1].offset;
  const uint64_t needed = base + l.window[1].bytes + l.window[2].bytes;
  if (needed > l.buffer_bytes || c.vcpu_buffer > UINT64_MAX - needed || (c.psp_load && c.psp_tmr == 0)) [[unlikely]] return false;
  Uvd7Windows w;
  w.bar[0] = c.psp_load ? c.psp_tmr : c.vcpu_buffer;
  w.offset[0] = c.psp_load ? 0 : static_cast<uint32_t>(kFirmwareOffset >> 3);
  w.size[0] = static_cast<uint32_t>(l.window[0].bytes);
  w.bar[1] = c.vcpu_buffer + base;
  w.offset[1] = kUvd7HeapOffset;
  w.size[1] = static_cast<uint32_t>(l.window[1].bytes);
  w.bar[2] = w.bar[1] + l.window[1].bytes;
  w.offset[2] = kUvd7StackOffset;
  w.size[2] = static_cast<uint32_t>(l.window[2].bytes);
  *out = w;
  return true;
}

EngineStatus AmdVideoUvd7::check(const AmdVideoUvd7Config& c) const {
  Uvd7Windows w;
  if (!uvd7_windows(c, &w)) [[unlikely]] return EngineStatus::BadConfig;
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order) || (c.ring & 63) != 0 || c.ring > UINT64_MAX - c.ring_bytes) [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  for (const AmdVideoUvd7Config::EncodeRing& e : c.encode) {
    if (!encode_ring_ok(e)) [[unlikely]] return EngineStatus::BadConfig;
  }
  return EngineStatus::Ok;
}

EngineStatus AmdVideoUvd7::finish() {
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  return EngineStatus::Ok;
}

EngineStatus AmdVideoUvd7::mc_resume(const AmdVideoUvd7Config& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  Uvd7Windows w;
  if (!uvd7_windows(c, &w)) [[unlikely]] return EngineStatus::BadConfig;
  regs_.write(u::kUvdLmiVcpuCache64bitBarLow, static_cast<uint32_t>(w.bar[0]));
  regs_.write(u::kUvdLmiVcpuCache64bitBarHigh, static_cast<uint32_t>(w.bar[0] >> 32));
  regs_.write(u::kUvdVcpuCacheOffset0, w.offset[0]);
  regs_.write(u::kUvdVcpuCacheSize0, w.size[0]);
  regs_.write(u::kUvdLmiVcpuCache164bitBarLow, static_cast<uint32_t>(w.bar[1]));
  regs_.write(u::kUvdLmiVcpuCache164bitBarHigh, static_cast<uint32_t>(w.bar[1] >> 32));
  regs_.write(u::kUvdVcpuCacheOffset1, w.offset[1]);
  regs_.write(u::kUvdVcpuCacheSize1, w.size[1]);
  regs_.write(u::kUvdLmiVcpuCache264bitBarLow, static_cast<uint32_t>(w.bar[2]));
  regs_.write(u::kUvdLmiVcpuCache264bitBarHigh, static_cast<uint32_t>(w.bar[2] >> 32));
  regs_.write(u::kUvdVcpuCacheOffset2, w.offset[2]);
  regs_.write(u::kUvdVcpuCacheSize2, w.size[2]);
  regs_.write(u::kUvdUdecAddrConfig, c.gb_addr_config);
  regs_.write(u::kUvdUdecDbAddrConfig, c.gb_addr_config);
  regs_.write(u::kUvdUdecDbwAddrConfig, c.gb_addr_config);
  regs_.write(u::kUvdGpScratch4, c.layout.max_sessions);
  return finish();
}

EngineStatus AmdVideoUvd7::prepare(const AmdVideoUvd7Config& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  regs_.clear_fault();
  regs_.clear_bits(u::kUvdPowerStatus, u::kUvdPowerStatus_UvdPgMode.mask());
  return mc_resume(c);
}

void AmdVideoUvd7::abandon() {
  // A VCPU that never started is left in reset with its clock off and the busy report cleared, so that nothing runs.
  regs_.write(u::kUvdSoftReset, kSoftVcpu);
  regs_.write(u::kUvdVcpuCntl, 0);
  regs_.clear_bits(u::kUvdLmiCtrl2, kStallArbUmc);
  regs_.write(u::kUvdStatus, 0);
}

EngineStatus AmdVideoUvd7::boot(const AmdVideoUvd7Config& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order)) [[unlikely]] return EngineStatus::BadConfig;
  regs_.clear_fault();
  regs_.clear_bits(u::kUvdCgcCtrl, u::kUvdCgcCtrl_DynClockMode.mask());                // 1
  regs_.clear_bits(u::kUvdMastintEn, u::kUvdMastintEn_VcpuEn.mask());                  // 2
  regs_.set_bits(u::kUvdLmiCtrl2, kStallArbUmc);                                       // 3
  time_.delay_us(1000);
  regs_.write(u::kUvdSoftReset, kSoftAll);                                             // 4
  time_.delay_us(5000);
  regs_.write(u::kUvdLmiCtrl, kLmiCtrl);                                               // 5 (little-endian hosts: no swapping)
  regs_.write(u::kUvdLmiSwapCntl, 0);
  regs_.write(u::kUvdMpSwapCntl, 0);
  regs_.write(u::kUvdMpcSetMuxa0, kMpcMuxA0);
  regs_.write(u::kUvdMpcSetMuxa1, 0);
  regs_.write(u::kUvdMpcSetMuxb0, kMpcMuxA0);
  regs_.write(u::kUvdMpcSetMuxb1, 0);
  regs_.write(u::kUvdMpcSetAlu, 0);
  regs_.write(u::kUvdMpcSetMux, kMpcMux);
  regs_.write(u::kUvdSoftReset, kSoftVcpu);                                            // 6
  time_.delay_us(5000);
  regs_.write(u::kUvdVcpuCntl, kClkEn);                                                // 7
  regs_.clear_bits(u::kUvdLmiCtrl2, kStallArbUmc);
  regs_.write(u::kUvdSoftReset, 0);                                                    // 8
  time_.delay_us(10'000);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  bool running = false;                                                                // 9
  for (uint32_t attempt = 0; attempt < kBootAttempts && !running; ++attempt) {
    running = wait_any(regs_, time_, u::kUvdStatus, kStatusRunning, kBootPolls, kBootPollUs);
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    if (running) break;
    // Not running: pulse the VCPU reset and try again.
    regs_.set_bits(u::kUvdSoftReset, kSoftVcpu);
    time_.delay_us(kVcpuPulseUs);
    regs_.clear_bits(u::kUvdSoftReset, kSoftVcpu);
    time_.delay_us(kVcpuPulseUs);
  }
  if (!running) [[unlikely]] {
    abandon();
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    return EngineStatus::BootTimeout;
  }
  regs_.set_bits(u::kUvdMastintEn, u::kUvdMastintEn_VcpuEn.mask() | u::kUvdMastintEn_SysEn.mask());   // 10
  regs_.clear_bits(u::kUvdStatus, 2u << u::kUvdStatus_VcpuReport.shift);
  regs_.write(u::kUvdRbcRbCntl, u::kUvdRbcRbCntl_RbBufsz.place(order) | u::kUvdRbcRbCntl_RbBlksz.place(1) | kRbNoFetch |
                                    u::kUvdRbcRbCntl_RbNoUpdate.mask() | u::kUvdRbcRbCntl_RbRptrWrEn.mask());   // 11
  regs_.write(u::kUvdRbcRbWptrCntl, 0);
  regs_.write(u::kUvdRbcRbRptrAddr, static_cast<uint32_t>(c.ring >> 32) >> 2);
  regs_.write(u::kUvdLmiRbcRb64bitBarLow, static_cast<uint32_t>(c.ring));
  regs_.write(u::kUvdLmiRbcRb64bitBarHigh, static_cast<uint32_t>(c.ring >> 32));
  regs_.write(u::kUvdRbcRbRptr, 0);
  regs_.write(u::kUvdRbcRbWptr, regs_.read(u::kUvdRbcRbRptr));
  regs_.clear_bits(u::kUvdRbcRbCntl, kRbNoFetch);
  const AmdVideoUvd7Config::EncodeRing& e0 = c.encode[0];                              // 12
  regs_.write(u::kUvdRbRptr, e0.wptr);
  regs_.write(u::kUvdRbWptr, e0.wptr);
  regs_.write(u::kUvdRbBaseLo, static_cast<uint32_t>(e0.address));
  regs_.write(u::kUvdRbBaseHi, static_cast<uint32_t>(e0.address >> 32));
  regs_.write(u::kUvdRbSize, e0.bytes / 4);
  const AmdVideoUvd7Config::EncodeRing& e1 = c.encode[1];
  regs_.write(u::kUvdRbRptr2, e1.wptr);
  regs_.write(u::kUvdRbWptr2, e1.wptr);
  regs_.write(u::kUvdRbBaseLo2, static_cast<uint32_t>(e1.address));
  regs_.write(u::kUvdRbBaseHi2, static_cast<uint32_t>(e1.address >> 32));
  regs_.write(u::kUvdRbSize2, e1.bytes / 4);
  return finish();
}

EngineStatus AmdVideoUvd7::start(const AmdVideoUvd7Config& c) {
  const EngineStatus prepared = prepare(c);
  if (prepared != EngineStatus::Ok) [[unlikely]] return prepared;
  return boot(c);
}

EngineStatus AmdVideoUvd7::stop() {
  regs_.clear_fault();
  regs_.write(u::kUvdRbcRbCntl, 0x11010101u);   // forces the RBC idle (7.3)
  regs_.set_bits(u::kUvdLmiCtrl2, kStallArbUmc);
  time_.delay_us(1000);
  regs_.write(u::kUvdSoftReset, kSoftVcpu);
  time_.delay_us(5000);
  regs_.write(u::kUvdVcpuCntl, 0);
  regs_.clear_bits(u::kUvdLmiCtrl2, kStallArbUmc);
  return finish();
}

}  // namespace hardware::amd_video
