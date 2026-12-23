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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHdp.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace hdp = reg::hdp;
namespace nbio = reg::nbio;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

constexpr uint32_t kMemPowerBits = hdp::kHdpMemPowerCtrl_IphMemPowerCtrlEn.mask() | hdp::kHdpMemPowerCtrl_IphMemPowerLsEn.mask() |
                                   hdp::kHdpMemPowerCtrl_IphMemPowerDsEn.mask() | hdp::kHdpMemPowerCtrl_IphMemPowerSdEn.mask() |
                                   hdp::kHdpMemPowerCtrl_RcMemPowerCtrlEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerLsEn.mask() |
                                   hdp::kHdpMemPowerCtrl_RcMemPowerDsEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerSdEn.mask();
constexpr uint32_t kMemClockOverrides = hdp::kHdpClkCntl_IphMemClkSoftOverride.mask() | hdp::kHdpClkCntl_RcMemClkSoftOverride.mask();
constexpr uint32_t kAllClockOverrides = kMemClockOverrides | hdp::kHdpClkCntl_DbusClkSoftOverride.mask() |
                                        hdp::kHdpClkCntl_DynClkSoftOverride.mask() | hdp::kHdpClkCntl_XdpRegClkSoftOverride.mask() |
                                        hdp::kHdpClkCntl_HdpRegClkSoftOverride.mask();

// The NBIO registers of the flush: the same place on NBIO 2.3 and 7.x (KernelRegisters 10, Navi2x.md 7.2.1).
constexpr uint32_t kDirectFlushWord = nbio::kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl.mmio / 4;
constexpr uint32_t kMemsizeWord = nbio::kRccDev0Epf0RccConfigMemsize.mmio / 4;

}  // namespace

void AmdNavi2xHdp::init() {
  (void)mmio_.update(word(hdp::kHdpMiscCntl), hdp::kHdpMiscCntl_FlushInvalidateCache.mask(),
                     hdp::kHdpMiscCntl_FlushInvalidateCache.mask());
}

uint32_t AmdNavi2xHdp::flush_word(bool direct) { return direct ? kDirectFlushWord : kHdpRemapFlushByte / 4; }

void AmdNavi2xHdp::flush(bool direct) {
  const uint32_t target = flush_word(direct);
  mmio_.write(target, 0);
  if (sequences_ != HdpSequences::kHdp52) return;
  // 5.2: post the write by reading the memory-size register; a virtual function (no remap) reads the flush register itself.
  (void)mmio_.read(direct ? target : kMemsizeWord);
}

void AmdNavi2xHdp::invalidate_read_cache() {
  const uint32_t w = word(hdp::kHdpReadCacheInvalidate);
  mmio_.write(w, hdp::kHdpReadCacheInvalidate_ReadCacheInvalidate.mask());
  (void)mmio_.read(w);
}

uint32_t AmdNavi2xHdp::memory_power_value(HdpSequences sequences, const HdpMemoryModes& modes) {
  uint32_t value = 0;
  if (sequences == HdpSequences::kHdp52) {
    // 5.2: one mode for both ATOMIC (the IPH bits) and RC, shut-down first, then light sleep, then deep sleep.
    if (modes.shut_down) {
      value = hdp::kHdpMemPowerCtrl_IphMemPowerSdEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerSdEn.mask();
    } else if (modes.light_sleep) {
      value = hdp::kHdpMemPowerCtrl_IphMemPowerLsEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerLsEn.mask();
    } else if (modes.deep_sleep) {
      value = hdp::kHdpMemPowerCtrl_IphMemPowerDsEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerDsEn.mask();
    }
  } else {
    // 5.0: light sleep first, then deep sleep; shut-down puts the RC memory in deep sleep (it must not shut down).
    if (modes.light_sleep) {
      value = hdp::kHdpMemPowerCtrl_IphMemPowerLsEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerLsEn.mask();
    } else if (modes.deep_sleep) {
      value = hdp::kHdpMemPowerCtrl_IphMemPowerDsEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerDsEn.mask();
    } else if (modes.shut_down) {
      value = hdp::kHdpMemPowerCtrl_IphMemPowerSdEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerDsEn.mask();
    }
  }
  if (value == 0) return 0;
  return value | hdp::kHdpMemPowerCtrl_IphMemPowerCtrlEn.mask() | hdp::kHdpMemPowerCtrl_RcMemPowerCtrlEn.mask();
}

HdpStatus AmdNavi2xHdp::set_memory_power(bool enable, const HdpMemoryModes& modes) {
  if (sequences_ == HdpSequences::kUnknown) [[unlikely]] return HdpStatus::kNotSupported;
  if (!modes.any()) return HdpStatus::kOk;
  const uint32_t clk = word(hdp::kHdpClkCntl);
  const uint32_t power = word(hdp::kHdpMemPowerCtrl);
  const uint32_t clk_value = mmio_.read(clk);
  if (clk_value == kAllOnes) [[unlikely]] return HdpStatus::kDeviceLost;
  // 1. Force the memory clocks on.
  mmio_.write(clk, clk_value | kMemClockOverrides);
  // 2. Every mode off.
  uint32_t power_value = mmio_.read(power) & ~kMemPowerBits;
  mmio_.write(power, power_value);
  // 3. One mode on.
  if (enable) {
    power_value |= memory_power_value(sequences_, modes);
    mmio_.write(power, power_value);
  }
  // 4. The clock overrides off again.
  mmio_.write(clk, clk_value & ~kMemClockOverrides);
  return HdpStatus::kOk;
}

HdpStatus AmdNavi2xHdp::set_medium_grain_gating(bool gate) {
  if (sequences_ == HdpSequences::kUnknown) [[unlikely]] return HdpStatus::kNotSupported;
  const uint32_t clk = word(hdp::kHdpClkCntl);
  const uint32_t old = mmio_.read(clk);
  if (old == kAllOnes) [[unlikely]] return HdpStatus::kDeviceLost;
  const uint32_t next = gate ? old & ~kAllClockOverrides : old | kAllClockOverrides;
  if (next != old) mmio_.write(clk, next);
  return HdpStatus::kOk;
}

HdpStatus set_athub_clock_gating(amd_core::AmdCoreMmio& mmio, bool mc_mgcg, bool mc_ls_and_hdp_ls, bool virtual_function,
                                 uint32_t athub_base) {
  if (virtual_function) [[unlikely]] return HdpStatus::kNotSupported;
  const uint32_t w = athub_base + reg::athub::kAthubMiscCntl.index;
  const uint32_t old = mmio.read(w);
  if (old == kAllOnes) [[unlikely]] return HdpStatus::kDeviceLost;
  const uint32_t cg = reg::athub::kAthubMiscCntl_CgEnable.mask();
  const uint32_t ls = reg::athub::kAthubMiscCntl_CgMemLsEnable.mask();
  const uint32_t next = (old & ~(cg | ls)) | (mc_mgcg ? cg : 0) | (mc_ls_and_hdp_ls ? ls : 0);
  if (next != old) mmio.write(w, next);
  return HdpStatus::kOk;
}

}  // namespace hardware::amd_navi2x
