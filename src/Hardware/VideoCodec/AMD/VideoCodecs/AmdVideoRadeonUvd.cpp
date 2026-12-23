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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRadeonUvd.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd.hpp"

namespace hardware::amd_video {

namespace {

namespace u = reg::uvd31;
namespace r = radeon_uvd_reg;

// The byte addresses of Sequences 8 against the uvd31 header the code names them by.
constexpr bool at(reg::Reg x, uint32_t byte) { return x.dword * 4 == byte && x.segment == 0 && !x.indirect; }
static_assert(at(u::kUvdGpcomVcpuCmd, 0xEF0C) && at(u::kUvdGpcomVcpuData0, 0xEF10) && at(u::kUvdGpcomVcpuData1, 0xEF14) &&
              at(u::kUvdNoOp, 0xEFFC) && at(u::kUvdSemaCntl, 0xF400) && at(u::kUvdLmiExt40Addr, 0xF498) && at(u::kUvdCgcGate, 0xF4A8) &&
              at(u::kUvdLmiCtrl2, 0xF4F4) && at(u::kUvdMastintEn, 0xF500) && at(u::kUvdFwStart, 0xF51C) && at(u::kUvdLmiAddrExt, 0xF594) &&
              at(u::kUvdLmiCtrl, 0xF598) && at(u::kUvdLmiSwapCntl, 0xF5B4) && at(u::kUvdMpSwapCntl, 0xF5BC) &&
              at(u::kUvdMpcSetMuxa0, 0xF5E4) && at(u::kUvdMpcSetMux, 0xF5F4) && at(u::kUvdVcpuCacheOffset0, 0xF608) &&
              at(u::kUvdVcpuCacheSize2, 0xF61C) && at(u::kUvdVcpuCntl, 0xF660) && at(u::kUvdSoftReset, 0xF680) &&
              at(u::kUvdRbcRbBase, 0xF68C) && at(u::kUvdRbcRbRptr, 0xF690) && at(u::kUvdRbcRbWptr, 0xF694) &&
              at(u::kUvdRbcRbWptrCntl, 0xF698) && at(u::kUvdRbcRbCntl, 0xF6A4) && at(u::kUvdStatus, 0xF6BC) &&
              at(u::kUvdSemaTimeoutStatus, 0xF6C0) && at(u::kUvdSemaWaitIncompleteTimeoutCntl, 0xF6C4) &&
              at(u::kUvdSemaWaitFaultTimeoutCntl, 0xF6C8) && at(u::kUvdSemaSignalIncompleteTimeoutCntl, 0xF6CC) &&
              at(u::kUvdContextId, 0xF6F4));
static_assert(u::kUvdVcpuCacheSize0.dword == u::kUvdVcpuCacheOffset0.dword + 1 && u::kUvdVcpuCacheOffset2.dword == u::kUvdVcpuCacheOffset0.dword + 4);

constexpr reg::Reg kWindows10[6] = {u::kUvdVcpuCacheOffset0, u::kUvdVcpuCacheSize0, u::kUvdVcpuCacheOffset1,
                                    u::kUvdVcpuCacheSize1,   u::kUvdVcpuCacheOffset2, u::kUvdVcpuCacheSize2};
constexpr reg::Reg kWindows22[6] = {r::kCacheOffset0, r::kCacheSize0, r::kCacheOffset1, r::kCacheSize1, r::kCacheOffset2, r::kCacheSize2};

constexpr uint32_t kSoftAll = u::kUvdSoftReset_LmiSoftReset.mask() | u::kUvdSoftReset_VcpuSoftReset.mask() |
                              u::kUvdSoftReset_LbsiSoftReset.mask() | u::kUvdSoftReset_RbcSoftReset.mask() |
                              u::kUvdSoftReset_CsmSoftReset.mask() | u::kUvdSoftReset_CxwSoftReset.mask() |
                              u::kUvdSoftReset_TapSoftReset.mask() | u::kUvdSoftReset_LmiUmcSoftReset.mask();
constexpr uint32_t kSoftVcpu = u::kUvdSoftReset_VcpuSoftReset.mask();
constexpr uint32_t kVcpuClkEn = u::kUvdVcpuCntl_ClkEn.mask();
static_assert(kVcpuClkEn == (1u << 9));
constexpr uint32_t kStallUmc = u::kUvdLmiCtrl2_StallArbUmc.mask();
static_assert(kStallUmc == (1u << 8));
constexpr uint32_t kLmiCtrl = 0x40u | (1u << 8) | (1u << 13) | (1u << 21) | (1u << 9) | (1u << 20);
static_assert(kLmiCtrl == 0x00302340u);
// The swap registers: 0 on a little-endian host, 0xA (LMI) and 0 (MP) on a big-endian one.
constexpr uint32_t kLmiSwap = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? 0xAu : 0u;
constexpr uint32_t kStatusRunning = 2;
constexpr uint32_t kBootAttempts = 10, kBootPolls = 100, kBootPollUs = 10'000, kVcpuPulseUs = 10'000;
constexpr uint32_t kRbBlksz1 = 1u << 8;
constexpr uint32_t kSemaTimeout = 0xFFFFF;

struct ChipRow {
  const char* name;
  RadeonUvdResume resume;
  uint32_t chip_id;    // UVD 2.2 only
};
constexpr ChipRow kChips[] = {
    {"R600", RadeonUvdResume::Uvd10, 0},         {"RV610", RadeonUvdResume::Uvd10, 0},       {"RV630", RadeonUvdResume::Uvd10, 0},
    {"RV670", RadeonUvdResume::Uvd10, 0},        {"RV620", RadeonUvdResume::Uvd10, 0},       {"RV635", RadeonUvdResume::Uvd10, 0},
    {"RS780", RadeonUvdResume::Uvd10, 0},        {"RS880", RadeonUvdResume::Uvd10, 0},       {"RV770", RadeonUvdResume::Uvd10, 0},
    {"RV730", RadeonUvdResume::Uvd22, 0x01000006}, {"RV710", RadeonUvdResume::Uvd22, 0x01000005}, {"RV740", RadeonUvdResume::Uvd22, 0x01000007},
    {"Cedar", RadeonUvdResume::Uvd22, 0x0100000B}, {"Redwood", RadeonUvdResume::Uvd22, 0x0100000A},
    {"Juniper", RadeonUvdResume::Uvd22, 0x01000009}, {"Cypress", RadeonUvdResume::Uvd22, 0x01000008},
    {"Hemlock", RadeonUvdResume::Uvd22, 0x01000008}, {"Palm", RadeonUvdResume::Uvd22, 0x0100000E},
    {"Sumo", RadeonUvdResume::Uvd22, 0x0100000C},  {"Sumo2", RadeonUvdResume::Uvd22, 0x0100000C},
    {"Barts", RadeonUvdResume::Uvd22, 0x01000010}, {"Turks", RadeonUvdResume::Uvd22, 0x01000011},
    {"Caicos", RadeonUvdResume::Uvd22, 0x01000012}, {"Cayman", RadeonUvdResume::Uvd22, 0x0100000F},
    {"Aruba", RadeonUvdResume::Uvd22, 0x01000017}, {"Tahiti", RadeonUvdResume::Uvd22, 0x01000014},
    {"Pitcairn", RadeonUvdResume::Uvd22, 0x01000016}, {"Verde", RadeonUvdResume::Uvd22, 0x01000015},
    {"Oland", RadeonUvdResume::Uvd22, 0x01000016}, {"Hainan", RadeonUvdResume::None, 0},
};
static_assert(sizeof(kChips) / sizeof(kChips[0]) == static_cast<uint32_t>(RadeonUvdChip::Count));

const ChipRow* row(RadeonUvdChip chip) {
  const uint32_t i = static_cast<uint32_t>(chip);
  if (i >= static_cast<uint32_t>(RadeonUvdChip::Count)) [[unlikely]] return nullptr;
  return &kChips[i];
}

}  // namespace

const char* radeon_uvd_chip_name(RadeonUvdChip chip) {
  const ChipRow* c = row(chip);
  return c ? c->name : "?";
}

RadeonUvdResume radeon_uvd_resume(RadeonUvdChip chip) {
  const ChipRow* c = row(chip);
  return c ? c->resume : RadeonUvdResume::None;
}

bool radeon_uvd_chip_id(RadeonUvdChip chip, uint32_t* id) {
  const ChipRow* c = row(chip);
  if (c == nullptr || c->resume != RadeonUvdResume::Uvd22) [[unlikely]] return false;
  *id = c->chip_id;
  return true;
}

bool radeon_uvd_layout(RadeonUvdChip chip, uint32_t firmware_bytes, uint32_t handles, uint64_t buffer, RadeonUvdLayout* out) {
  const RadeonUvdResume resume = radeon_uvd_resume(chip);
  if (resume == RadeonUvdResume::None || firmware_bytes == 0 || handles == 0 || handles > kRadeonUvdMaxHandles) [[unlikely]] return false;
  if ((buffer & 7) != 0 || buffer >= kAddress40) [[unlikely]] return false;
  const bool v10 = resume == RadeonUvdResume::Uvd10;
  uint64_t fw = 0;
  if (!page_align(uint64_t{firmware_bytes} + (v10 ? 0 : 4), &fw)) [[unlikely]] return false;
  const uint64_t lead = v10 ? kRadeonUvd10FirmwareOffset : 0;
  const uint64_t stack = uint64_t{kRadeonUvdStackBytes} + uint64_t{kRadeonUvdSessionBytes} * handles;
  const uint64_t bytes = lead + fw + kRadeonUvdHeapBytes + stack;   // small terms: no wrap
  if (!uvd_segment_ok(buffer, bytes)) [[unlikely]] return false;
  const uint64_t base = (buffer >> 3) + lead / 8;
  const uint64_t offsets[3] = {base, base + fw / 8, base + fw / 8 + kRadeonUvdHeapBytes / 8};
  const uint64_t sizes[3] = {fw / 8, kRadeonUvdHeapBytes / 8, stack / 8};
  RadeonUvdLayout layout;
  layout.resume = resume;
  for (uint32_t i = 0; i < 3; ++i) {
    layout.offset[i] = static_cast<uint32_t>(offsets[i]);   // the register keeps bits 34:3 (radeon's WREG32 of the same value)
    layout.size[i] = static_cast<uint32_t>(sizes[i]);
  }
  layout.buffer_bytes = bytes;
  *out = layout;
  return true;
}

EngineStatus AmdVideoRadeonUvd::check(const AmdVideoRadeonUvdConfig& c) const {
  const RadeonUvdResume resume = radeon_uvd_resume(c.chip);
  if (resume == RadeonUvdResume::None) [[unlikely]] return EngineStatus::Unsupported;
  if (c.layout.resume != resume || c.layout.buffer_bytes == 0 || !uvd_segment_ok(c.buffer, c.layout.buffer_bytes)) [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order) || (c.ring & 63) != 0 || c.ring >= kAddress40 || c.ring_bytes > kAddress40 - c.ring) [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  return EngineStatus::Ok;
}

EngineStatus AmdVideoRadeonUvd::finish() { return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok; }

EngineStatus AmdVideoRadeonUvd::resume(const AmdVideoRadeonUvdConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  regs_.clear_fault();
  const bool v10 = c.layout.resume == RadeonUvdResume::Uvd10;
  const reg::Reg* windows = v10 ? kWindows10 : kWindows22;
  for (uint32_t i = 0; i < 3; ++i) {
    regs_.write(windows[2 * i], c.layout.offset[i]);
    regs_.write(windows[2 * i + 1], c.layout.size[i]);
  }
  const uint32_t a = uvd_addr_ext_nibble(c.buffer);
  regs_.write(u::kUvdLmiAddrExt, (a << 12) | a);
  regs_.write(u::kUvdLmiExt40Addr, uvd_ext40(c.buffer, kExt40IndexVcpu));
  if (v10) {
    regs_.write(u::kUvdFwStart, c.firmware_first_dword);
  } else {
    uint32_t id = 0;
    if (!radeon_uvd_chip_id(c.chip, &id)) [[unlikely]] return EngineStatus::Unsupported;
    regs_.write(r::kVcpuChipId, id);
  }
  return finish();
}

EngineStatus AmdVideoRadeonUvd::start(const AmdVideoRadeonUvdConfig& c) {
  const EngineStatus valid = check(c);
  if (valid != EngineStatus::Ok) [[unlikely]] return valid;
  uint32_t order = 0;
  if (!ring_order(c.ring_bytes, &order)) [[unlikely]] return EngineStatus::BadConfig;
  regs_.clear_fault();
  regs_.write(u::kUvdCgcGate, 0);                                                    // 1
  regs_.clear_bits(u::kUvdMastintEn, 1u << 1);                                       // 2
  regs_.set_bits(u::kUvdLmiCtrl2, kStallUmc);                                        // 3
  regs_.set_bits(r::kRbArbCtrl, r::kRbArbCtrlStall);
  time_.delay_us(1000);
  regs_.write(u::kUvdSoftReset, kSoftAll);                                           // 4
  time_.delay_us(5000);
  platform_.uvd_block_reset(false);                                                  // 5
  time_.delay_us(5000);
  regs_.write(u::kUvdLmiCtrl, kLmiCtrl);                                             // 6
  regs_.write(u::kUvdLmiSwapCntl, kLmiSwap);                                         // 7
  regs_.write(u::kUvdMpSwapCntl, 0);
  regs_.write(u::kUvdMpcSetMuxa0, kUvdMpcMuxA0);
  regs_.write(u::kUvdMpcSetMuxa1, 0);
  regs_.write(u::kUvdMpcSetMuxb0, kUvdMpcMuxA0);
  regs_.write(u::kUvdMpcSetMuxb1, 0);
  regs_.write(u::kUvdMpcSetAlu, 0);
  regs_.write(u::kUvdMpcSetMux, kUvdMpcMux);
  regs_.write(u::kUvdSoftReset, kSoftVcpu);                                          // 8
  time_.delay_us(5000);
  regs_.write(u::kUvdVcpuCntl, kVcpuClkEn);                                          // 9
  regs_.clear_bits(u::kUvdLmiCtrl2, kStallUmc);
  regs_.clear_bits(r::kRbArbCtrl, r::kRbArbCtrlStall);
  regs_.write(u::kUvdSoftReset, 0);                                                  // 10
  time_.delay_us(10'000);
  if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  bool running = false;                                                              // 11
  for (uint32_t attempt = 0; attempt < kBootAttempts && !running; ++attempt) {
    running = wait_any(regs_, time_, u::kUvdStatus, kStatusRunning, kBootPolls, kBootPollUs);
    if (running) break;
    if (regs_.fault()) [[unlikely]] return EngineStatus::RegisterFault;
    regs_.set_bits(u::kUvdSoftReset, kSoftVcpu);
    time_.delay_us(kVcpuPulseUs);
    regs_.clear_bits(u::kUvdSoftReset, kSoftVcpu);
    time_.delay_us(kVcpuPulseUs);
  }
  if (!running) [[unlikely]] {
    // Nothing left running: the VCPU in reset with its clock off.
    regs_.write(u::kUvdSoftReset, kSoftVcpu);
    regs_.write(u::kUvdVcpuCntl, 0);
    return regs_.fault() ? EngineStatus::RegisterFault : EngineStatus::BootTimeout;
  }
  regs_.set_bits(u::kUvdMastintEn, 3u << 1);                                         // 12
  regs_.write(u::kUvdRbcRbCntl, kUvdRbcIdle);                                        // 13
  regs_.write(u::kUvdRbcRbWptrCntl, 0);
  regs_.write(u::kUvdLmiExt40Addr, uvd_ext40(c.ring, kExt40IndexRing));
  regs_.write(u::kUvdRbcRbRptr, 0);
  regs_.write(u::kUvdRbcRbWptr, regs_.read(u::kUvdRbcRbRptr));
  regs_.write(u::kUvdRbcRbBase, static_cast<uint32_t>(c.ring));
  regs_.update(u::kUvdRbcRbCntl, 0x11F1Fu, kRbBlksz1 | order);
  return finish();
}

EngineStatus AmdVideoRadeonUvd::stop() {
  regs_.clear_fault();
  regs_.write(u::kUvdRbcRbCntl, kUvdRbcIdle);
  regs_.set_bits(u::kUvdLmiCtrl2, kStallUmc);
  regs_.set_bits(r::kRbArbCtrl, r::kRbArbCtrlStall);
  time_.delay_us(1000);
  regs_.write(u::kUvdSoftReset, kSoftVcpu);
  time_.delay_us(5000);
  regs_.write(u::kUvdVcpuCntl, 0);
  regs_.clear_bits(u::kUvdLmiCtrl2, kStallUmc);
  regs_.clear_bits(r::kRbArbCtrl, r::kRbArbCtrlStall);
  return finish();
}

bool radeon_uvd_init_packets(DwordWriter& w) {
  // The order of uvd_init_ring_packets (the document gives none for the three timeouts).
  const reg::Reg timeouts[3] = {u::kUvdSemaWaitFaultTimeoutCntl, u::kUvdSemaWaitIncompleteTimeoutCntl,
                                u::kUvdSemaSignalIncompleteTimeoutCntl};
  for (const reg::Reg& t : timeouts) {
    w.put(packet0(t.dword));
    w.put(kSemaTimeout);
  }
  w.put(packet0(u::kUvdSemaTimeoutStatus.dword));
  w.put(8);
  w.put(packet0(u::kUvdSemaCntl.dword));
  w.put(3);
  return w.ok();
}

bool radeon_uvd_fence_packets(DwordWriter& w, RadeonUvdResume resume, uint64_t address, uint32_t sequence) {
  if (resume == RadeonUvdResume::None || !fence40_ok(address)) [[unlikely]] return false;
  if (resume == RadeonUvdResume::Uvd10) {
    w.put(packet0(u::kUvdGpcomVcpuData0.dword));
    w.put(static_cast<uint32_t>(address));
    w.put(packet0(u::kUvdGpcomVcpuData1.dword));
    w.put(sequence);
  } else {
    w.put(packet0(u::kUvdContextId.dword));
    w.put(sequence);
    w.put(packet0(u::kUvdGpcomVcpuData0.dword));
    w.put(static_cast<uint32_t>(address));
    w.put(packet0(u::kUvdGpcomVcpuData1.dword));
    w.put(static_cast<uint32_t>(address >> 32) & 0xFF);
  }
  w.put(packet0(u::kUvdGpcomVcpuCmd.dword));
  w.put(0);
  w.put(packet0(u::kUvdGpcomVcpuData0.dword));
  w.put(0);
  w.put(packet0(u::kUvdGpcomVcpuData1.dword));
  w.put(0);
  w.put(packet0(u::kUvdGpcomVcpuCmd.dword));
  w.put(2);
  return w.ok();
}

bool radeon_uvd_semaphore_packets(DwordWriter& w, RadeonUvdResume resume, uint64_t address, bool wait) {
  if (resume != RadeonUvdResume::Uvd22 || (address & 7) != 0 || address >= (uint64_t{1} << 43)) [[unlikely]] return false;
  w.put(packet0(r::kSemaAddrLow.dword));
  w.put(static_cast<uint32_t>(address >> 3) & 0xFFFFF);
  w.put(packet0(r::kSemaAddrHigh.dword));
  w.put(static_cast<uint32_t>(address >> 23) & 0xFFFFF);
  w.put(packet0(r::kSemaCmd.dword));
  w.put(wait ? 1 : 0);
  return w.ok();
}

RadeonUvdClocks radeon_uvd_boot_clocks(RadeonUvdChip chip) {
  if (radeon_uvd_resume(chip) == RadeonUvdResume::None) [[unlikely]] return RadeonUvdClocks{};
  return chip < RadeonUvdChip::RV740 ? RadeonUvdClocks{10000, 10000} : RadeonUvdClocks{53300, 40000};
}

EngineStatus radeon_uvd_chip_quirks(AmdVideoRegisters& regs, RadeonUvdChip chip) {
  const bool mc = chip == RadeonUvdChip::RV610 || chip == RadeonUvdChip::RV630 || chip == RadeonUvdChip::RV620;
  const bool vcpu = mc || chip == RadeonUvdChip::RV670 || chip == RadeonUvdChip::RV635;
  regs.clear_fault();
  if (mc) {
    regs.write(r::kMcConfig, 0);
    regs.write(r::kMcConfig, 1u << 4);
    regs.write(r::kRsDqRdRetConf, 0x3F);
    regs.write(r::kMcConfig, 0x1F);
  }
  if (vcpu) regs.set_bits(u::kUvdVcpuCntl, 1u << 4);
  return regs.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

}  // namespace hardware::amd_video
