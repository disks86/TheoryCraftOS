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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"

namespace hardware::intel_display_legacy {

namespace {

// FDI_TX_CTL 29:28 and the IBX FDI_RX_CTL pattern field (0 pattern 1, 1 pattern 2, 2 idle, 3 none).
constexpr driver::RegisterField kPatternField{28, 2};
// The Ivy Bridge FDI_TX_CTL and CPT FDI_RX_CTL pattern field 9:8.
constexpr driver::RegisterField kPatternFieldCpt = reg::kFdiLinkTrainPatternMaskCpt;
// FDI_RX_CTL bpc 18:16: the TRANSCONF bpc field (7:5) shifted left by 11.
constexpr driver::RegisterField kRxBpcField{16, 3};
constexpr uint32_t kRxLockBits = reg::kFdiRxSymbolLock | reg::kFdiRxBitLock;
constexpr uint32_t kPowerDownMask = reg::kFdiRxPwrdnLane1Mask.mask() | reg::kFdiRxPwrdnLane0Mask.mask();
constexpr uint32_t kPowerDown22 = reg::kFdiRxPwrdnLane1Mask.place(2) | reg::kFdiRxPwrdnLane0Mask.place(2);
constexpr uint32_t kSnbRxMisc = reg::kFdiRxTp1ToTp248 | reg::kFdiRxFdiDelay90;

[[nodiscard]] bool manual_fdi_platform(Platform p) {
  return p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge;
}

[[nodiscard]] bool valid_fdi_lanes(uint32_t lanes) { return lanes >= 1 && lanes <= 4; }

[[nodiscard]] DisplayStatus check_fdi(const DisplayIo& io, uint8_t pipe) {
  if (!manual_fdi_platform(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  return DisplayStatus::Ok;
}

// The receiver's pattern field: bits 9:8 behind a Cougar Point receiver, 29:28 behind Ibex Peak.
[[nodiscard]] bool cpt_receiver(const DisplayIo& io) { return io.chip().pch == Pch::CougarPoint; }

[[nodiscard]] uint32_t rx_bpc_bits(const DisplayIo& io, uint8_t pipe) {
  return kRxBpcField.place(reg::kTransconfBpcMask.take(io.read(reg::kTransconf, pipe)));
}

// Pattern 1 or 2 on the transmitter (Ivy Bridge in 9:8, the others in 29:28) and on the receiver (CPT 9:8, IBX 29:28).
[[nodiscard]] uint32_t with_tx_pattern(const DisplayIo& io, uint32_t tx, uint32_t pattern) {
  if (io.platform() == Platform::IvyBridge) return (tx & ~kPatternFieldCpt.mask()) | kPatternFieldCpt.place(pattern);
  return (tx & ~kPatternField.mask()) | kPatternField.place(pattern);
}
[[nodiscard]] uint32_t with_rx_pattern(const DisplayIo& io, uint32_t rx, uint32_t pattern) {
  if (cpt_receiver(io)) return (rx & ~kPatternFieldCpt.mask()) | kPatternFieldCpt.place(pattern);
  return (rx & ~kPatternField.mask()) | kPatternField.place(pattern);
}
[[nodiscard]] uint32_t with_code(uint32_t tx, uint8_t index) {
  return (tx & ~reg::kFdiLinkTrainVolEmpMask.mask()) | reg::kFdiLinkTrainVolEmpMask.place(kFdiSnbCodes[index]);
}
[[nodiscard]] uint32_t with_width(uint32_t value, uint32_t lanes) {
  return (value & ~reg::kFdiDpPortWidthMask.mask()) | reg::kFdiDpPortWidthMask.place(lanes - 1);
}

// Step 1 of every manual training: the lock bits unmasked in FDI_RX_IMR, posting read, 150 us.
void unmask_locks(const DisplayIo& io, uint8_t pipe) {
  io.modify(reg::kFdiRxImr, kRxLockBits, 0, pipe);
  io.post(reg::kFdiRxImr, pipe);
  io.delay_us(kFdiTrainSettleUs);
}

// Copies the TU size field of the CPU transcoder's data M register into FDI_RX_TUSIZE1.
void copy_tu_size(const DisplayIo& io, uint8_t pipe) {
  io.write(reg::kFdiRxTusize1, io.read(reg::kPipeDataM1, pipe) & reg::kTuSizeMask.mask(), pipe);
}

// Reads FDI_RX_IIR up to `tries` times, `interval_us` apart; on `lock` writes the value read back (which clears it) and returns true.
// `or_lock` also counts as success (Ivy Bridge: symbol lock already set during the bit-lock phase).
[[nodiscard]] bool wait_lock(const DisplayIo& io, uint8_t pipe, uint32_t lock, uint32_t or_lock, uint32_t tries, uint64_t interval_us) {
  for (uint32_t i = 0; i < tries; ++i) {
    const uint32_t iir = io.read(reg::kFdiRxIir, pipe);
    if ((iir & (lock | or_lock)) != 0) {
      io.write(reg::kFdiRxIir, iir | lock, pipe);
      return true;
    }
    if (interval_us != 0) io.delay_us(interval_us);
  }
  return false;
}

DisplayStatus train_ironlake(const DisplayIo& io, uint8_t pipe, uint32_t lanes) {
  copy_tu_size(io, pipe);
  unmask_locks(io, pipe);
  // Step 2: pattern 1 on both sides, enabled.
  io.write(reg::kFdiTxCtl, with_tx_pattern(io, with_width(io.read(reg::kFdiTxCtl, pipe), lanes), 0) | reg::kFdiTxEnable, pipe);
  io.write(reg::kFdiRxCtl, with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 0) | reg::kFdiRxEnable, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiTrainSettleUs);
  // Step 3: the phase sync pointer, override first, then override and enable.
  io.write(reg::kFdiRxChicken, reg::kFdiRxPhaseSyncPointerOvr, pipe);
  io.write(reg::kFdiRxChicken, reg::kFdiRxPhaseSyncPointerOvr | reg::kFdiRxPhaseSyncPointerEn, pipe);
  // Step 4.
  if (!wait_lock(io, pipe, reg::kFdiRxBitLock, 0, 5, 0)) [[unlikely]] return DisplayStatus::LinkFailed;
  // Step 5.
  io.write(reg::kFdiTxCtl, with_tx_pattern(io, io.read(reg::kFdiTxCtl, pipe), 1), pipe);
  io.write(reg::kFdiRxCtl, with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 1), pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiTrainSettleUs);
  if (!wait_lock(io, pipe, reg::kFdiRxSymbolLock, 0, 5, 0)) [[unlikely]] return DisplayStatus::LinkFailed;
  return DisplayStatus::Ok;
}

// Sandy Bridge: the four codes, each 500 us, then up to five reads 50 us apart. Returns the index of the code that locked.
[[nodiscard]] Optional<uint8_t> snb_try_codes(const DisplayIo& io, uint8_t pipe, uint32_t lock) {
  for (uint8_t i = 0; i < 4; ++i) {
    io.write(reg::kFdiTxCtl, with_code(io.read(reg::kFdiTxCtl, pipe), i), pipe);
    io.post(reg::kFdiTxCtl, pipe);
    io.delay_us(kFdiSnbCodeDelayUs);
    if (wait_lock(io, pipe, lock, 0, 5, kFdiSnbPollUs)) return i;
  }
  return {};
}

DisplayStatus train_sandybridge(const DisplayIo& io, uint8_t pipe, uint32_t lanes, FdiTrainResult* result) {
  copy_tu_size(io, pipe);
  unmask_locks(io, pipe);
  io.write(reg::kFdiTxCtl, with_code(with_tx_pattern(io, with_width(io.read(reg::kFdiTxCtl, pipe), lanes), 0), 0) | reg::kFdiTxEnable, pipe);
  io.write(reg::kFdiRxMisc, kSnbRxMisc, pipe);
  io.write(reg::kFdiRxCtl, with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 0) | reg::kFdiRxEnable, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiTrainSettleUs);
  const Optional<uint8_t> bit = snb_try_codes(io, pipe, reg::kFdiRxBitLock);
  if (!bit) [[unlikely]] return DisplayStatus::LinkFailed;
  // Pattern 2, starting again from 400 mV / 0 dB.
  io.write(reg::kFdiTxCtl, with_code(with_tx_pattern(io, io.read(reg::kFdiTxCtl, pipe), 1), 0), pipe);
  io.write(reg::kFdiRxCtl, with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 1), pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiTrainSettleUs);
  const Optional<uint8_t> symbol = snb_try_codes(io, pipe, reg::kFdiRxSymbolLock);
  if (!symbol) [[unlikely]] return DisplayStatus::LinkFailed;
  if (result) {
    result->bit_lock_code = *bit;
    result->symbol_lock_code = *symbol;
  }
  return DisplayStatus::Ok;
}

DisplayStatus train_ivybridge(const DisplayIo& io, uint8_t pipe, uint32_t lanes, FdiTrainResult* result) {
  unmask_locks(io, pipe);
  copy_tu_size(io, pipe);
  for (uint8_t j = 0; j < 8; ++j) {
    const uint8_t code = static_cast<uint8_t>(j / 2);
    // 2.1: both sides off, auto training off, pattern 1.
    uint32_t tx = io.read(reg::kFdiTxCtl, pipe) & ~(reg::kFdiTxEnable | reg::kFdiLinkTrainAuto | kPatternFieldCpt.mask());
    io.write(reg::kFdiTxCtl, tx, pipe);
    uint32_t rx = io.read(reg::kFdiRxCtl, pipe) & ~(reg::kFdiRxEnable | reg::kFdiLinkTrainAuto | kPatternFieldCpt.mask());
    io.write(reg::kFdiRxCtl, rx, pipe);
    io.post(reg::kFdiRxCtl, pipe);
    io.delay_us(1);
    // 2.2: width, pattern 1, the code, composite sync, enabled.
    tx = with_code(with_width(tx, lanes), code) | reg::kFdiLinkTrainPattern1Ivb | reg::kFdiCompositeSync | reg::kFdiTxEnable;
    io.write(reg::kFdiTxCtl, tx, pipe);
    io.write(reg::kFdiRxMisc, kSnbRxMisc, pipe);
    rx |= reg::kFdiLinkTrainPattern1Cpt | reg::kFdiCompositeSync | reg::kFdiRxEnable;
    io.write(reg::kFdiRxCtl, rx, pipe);
    io.post(reg::kFdiRxCtl, pipe);
    io.delay_us(1);
    // 2.3.
    if (!wait_lock(io, pipe, reg::kFdiRxBitLock, reg::kFdiRxSymbolLock, 4, 1)) continue;
    // 2.4: pattern 2 on both sides.
    io.write(reg::kFdiTxCtl, with_tx_pattern(io, io.read(reg::kFdiTxCtl, pipe), 1), pipe);
    io.write(reg::kFdiRxCtl, with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 1), pipe);
    io.post(reg::kFdiRxCtl, pipe);
    io.delay_us(2);
    if (wait_lock(io, pipe, reg::kFdiRxSymbolLock, 0, 4, 2)) {
      if (result) {
        result->bit_lock_code = code;
        result->symbol_lock_code = code;
        result->attempt = j;
      }
      return DisplayStatus::Ok;
    }
  }
  return DisplayStatus::LinkFailed;
}

[[nodiscard]] bool ddi_buffer_idle(const DisplayIo& io) {
  return io.wait(reg::kDdiBufCtl, reg::kDdiBufIsIdle, reg::kDdiBufIsIdle, kDdiBufferIdleTimeoutUs, 10, kPortE);
}

}  // namespace

// --- FDI PLLs

DisplayStatus fdi_pll_enable(const DisplayIo& io, uint8_t pipe, uint32_t lanes) {
  if (const DisplayStatus s = check_fdi(io, pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!valid_fdi_lanes(lanes)) [[unlikely]] return DisplayStatus::InvalidArgument;
  uint32_t rx = with_width(io.read(reg::kFdiRxCtl, pipe), lanes);
  rx = (rx & ~kRxBpcField.mask()) | rx_bpc_bits(io, pipe);
  io.write(reg::kFdiRxCtl, rx | reg::kFdiRxPllEnable, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiRxPllDelayUs);
  io.modify(reg::kFdiRxCtl, 0, reg::kFdiPcdclk, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiPcdclkDelayUs);
  const uint32_t tx = io.read(reg::kFdiTxCtl, pipe);
  if ((tx & reg::kFdiTxPllEnable) == 0) {
    io.write(reg::kFdiTxCtl, tx | reg::kFdiTxPllEnable, pipe);
    io.post(reg::kFdiTxCtl, pipe);
    io.delay_us(kFdiTxPllDelayUs);
  }
  return DisplayStatus::Ok;
}

DisplayStatus fdi_pll_disable(const DisplayIo& io, uint8_t pipe) {
  if (const DisplayStatus s = check_fdi(io, pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
  io.modify(reg::kFdiRxCtl, reg::kFdiPcdclk, 0, pipe);
  io.modify(reg::kFdiTxCtl, reg::kFdiTxPllEnable, 0, pipe);
  io.post(reg::kFdiTxCtl, pipe);
  io.delay_us(kFdiPllOffDelayUs);
  io.modify(reg::kFdiRxCtl, reg::kFdiRxPllEnable, 0, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiPllOffDelayUs);
  return DisplayStatus::Ok;
}

// --- Training

DisplayStatus fdi_train(const DisplayIo& io, uint8_t pipe, uint32_t lanes, FdiTrainResult* result) {
  if (const DisplayStatus s = check_fdi(io, pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!valid_fdi_lanes(lanes)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const Pch pch = io.chip().pch;
  if (pch != Pch::IbexPeak && pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  // Ironlake pairs with Ibex Peak only; Ivy Bridge trains a Cougar Point receiver only.
  if ((io.platform() == Platform::Ironlake && pch != Pch::IbexPeak) || (io.platform() == Platform::IvyBridge && pch != Pch::CougarPoint))
      [[unlikely]] {
    return DisplayStatus::WrongPlatform;
  }
  const bool running = (io.read(reg::kTransconf, pipe) & reg::kTransconfStateEnable) != 0;
  const bool plls = (io.read(reg::kFdiTxCtl, pipe) & reg::kFdiTxPllEnable) != 0 && (io.read(reg::kFdiRxCtl, pipe) & reg::kFdiRxPllEnable) != 0;
  if (!running || !plls) [[unlikely]] return DisplayStatus::WrongState;
  switch (io.platform()) {
    case Platform::Ironlake: return train_ironlake(io, pipe, lanes);
    case Platform::SandyBridge: return train_sandybridge(io, pipe, lanes, result);
    default: return train_ivybridge(io, pipe, lanes, result);
  }
}

DisplayStatus fdi_set_normal(const DisplayIo& io, uint8_t pipe) {
  if (const DisplayStatus s = check_fdi(io, pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
  io.write(reg::kFdiTxCtl, with_tx_pattern(io, io.read(reg::kFdiTxCtl, pipe), 3) | reg::kFdiTxEnhanceFrameEnable, pipe);
  io.write(reg::kFdiRxCtl, with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 3) | reg::kFdiRxEnhanceFrameEnable, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiNormalDelayUs);
  if (io.platform() == Platform::IvyBridge) io.modify(reg::kFdiRxCtl, 0, reg::kFdiFsErrcEnable | reg::kFdiFeErrcEnable, pipe);
  return DisplayStatus::Ok;
}

DisplayStatus fdi_disable(const DisplayIo& io, uint8_t pipe) {
  if (const DisplayStatus s = check_fdi(io, pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
  io.modify(reg::kFdiTxCtl, reg::kFdiTxEnable, 0, pipe);
  io.post(reg::kFdiTxCtl, pipe);
  const uint32_t bpc = rx_bpc_bits(io, pipe);
  io.write(reg::kFdiRxCtl, (io.read(reg::kFdiRxCtl, pipe) & ~(reg::kFdiRxEnable | kRxBpcField.mask())) | bpc, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiDisableDelayUs);
  if (io.chip().pch == Pch::IbexPeak) io.write(reg::kFdiRxChicken, reg::kFdiRxPhaseSyncPointerOvr, pipe);
  // Pattern 1 on both sides: both transmitter fields (29:28 and Ivy Bridge's 9:8) are 0 for pattern 1.
  io.write(reg::kFdiTxCtl, io.read(reg::kFdiTxCtl, pipe) & ~(kPatternField.mask() | (io.platform() == Platform::IvyBridge ? kPatternFieldCpt.mask() : 0u)),
           pipe);
  io.write(reg::kFdiRxCtl, (with_rx_pattern(io, io.read(reg::kFdiRxCtl, pipe), 0) & ~kRxBpcField.mask()) | bpc, pipe);
  io.post(reg::kFdiRxCtl, pipe);
  io.delay_us(kFdiDisableDelayUs);
  return DisplayStatus::Ok;
}

DisplayStatus ivb_update_fdi_bifurcation(const DisplayIo& io, uint32_t lanes_b, uint32_t lanes_c) {
  if (io.platform() != Platform::IvyBridge) [[unlikely]] return DisplayStatus::WrongPlatform;
  const bool want = ivb_fdi_bifurcation(lanes_b, lanes_c);
  const uint32_t chicken = io.read(reg::kSouthChicken1);
  if (((chicken & reg::kFdiBcBifurcationSelect) != 0) == want) return DisplayStatus::Ok;
  const bool rx_on = (io.read(reg::kFdiRxCtl, kPipeB) & reg::kFdiRxEnable) != 0 || (io.read(reg::kFdiRxCtl, kPipeC) & reg::kFdiRxEnable) != 0;
  if (rx_on) [[unlikely]] return DisplayStatus::WrongState;
  io.write(reg::kSouthChicken1, want ? (chicken | reg::kFdiBcBifurcationSelect) : (chicken & ~reg::kFdiBcBifurcationSelect));
  io.post(reg::kSouthChicken1);
  return DisplayStatus::Ok;
}

// --- Haswell/Broadwell

DisplayStatus hsw_fdi_train(const DisplayIo& io, const HswFdiSettings& settings, FdiTrainResult* result) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (settings.lanes != 1 && settings.lanes != 2) [[unlikely]] return DisplayStatus::InvalidArgument;
  const ArrayView<const tables::DdiBufferTranslation> levels = ddi_fdi_translations(io.platform());
  if (const DisplayStatus s = ddi_write_translations(io, kPortE, levels); s != DisplayStatus::Ok) [[unlikely]] return s;
  // Step 1.
  io.write(reg::kFdiRxMisc, kPowerDown22 | kSnbRxMisc, kPipeA);
  // Step 2.
  uint32_t rx = reg::kFdiRxPllEnable | reg::kFdiDpPortWidthMask.place(settings.lanes - 1) | reg::kFdiRxEnhanceFrameEnable |
                (settings.polarity_reversed ? reg::kFdiRxPolarityReversedLpt : 0u);
  io.write(reg::kFdiRxCtl, rx, kPipeA);
  io.post(reg::kFdiRxCtl, kPipeA);
  io.delay_us(kHswFdiRxPllDelayUs);
  rx |= reg::kFdiPcdclk;
  io.write(reg::kFdiRxCtl, rx, kPipeA);
  // Step 3.
  io.write(reg::kPortClkSel, reg::kPortClkSelSpll, kPortE);
  // Step 4: each buffer level twice.
  const uint32_t tp_train = reg::kDpTpCtlFdiAutotrain | reg::kDpTpCtlEnhancedFrameEnable | reg::kDpTpCtlLinkTrainPat1 | reg::kDpTpCtlEnable;
  const uint32_t attempts = static_cast<uint32_t>(levels.size()) * 2;
  for (uint32_t i = 0; i < attempts; ++i) {
    io.write(reg::kDpTpCtl, tp_train, kPortE);
    io.write(reg::kDdiBufCtl, reg::kDdiBufCtlEnable | reg::kDdiPortWidthMask.place(settings.lanes - 1) | reg::kDdiBufEmpMask.place(i / 2), kPortE);
    io.post(reg::kDdiBufCtl, kPortE);
    io.delay_us(kHswFdiBufferDelayUs);
    io.write(reg::kFdiRxTusize1, reg::kTuSizeMask.place(64 - 1), kPipeA);
    rx |= reg::kFdiRxEnable | reg::kFdiLinkTrainAuto;
    io.write(reg::kFdiRxCtl, rx, kPipeA);
    io.post(reg::kFdiRxCtl, kPipeA);
    io.delay_us(kHswFdiRxEnableDelayUs);
    io.modify(reg::kFdiRxMisc, kPowerDownMask, 0, kPipeA);
    io.post(reg::kFdiRxMisc, kPipeA);
    io.delay_us(kHswFdiLaneDelayUs);
    if ((io.read(reg::kDpTpStatus, kPortE) & reg::kDpTpStatusAutotrainDone) != 0) {
      // Step 5.
      io.write(reg::kDpTpCtl, reg::kDpTpCtlFdiAutotrain | reg::kDpTpCtlLinkTrainNormal | reg::kDpTpCtlEnhancedFrameEnable | reg::kDpTpCtlEnable,
               kPortE);
      if (result) result->attempt = static_cast<uint8_t>(i);
      return DisplayStatus::Ok;
    }
    // Step 4.6: undo.
    rx &= ~reg::kFdiRxEnable;
    io.write(reg::kFdiRxCtl, rx, kPipeA);
    io.modify(reg::kDdiBufCtl, reg::kDdiBufCtlEnable, 0, kPortE);
    io.modify(reg::kDpTpCtl, reg::kDpTpCtlEnable, 0, kPortE);
    if (!ddi_buffer_idle(io)) [[unlikely]] return DisplayStatus::Timeout;
    io.modify(reg::kFdiRxMisc, kPowerDownMask, kPowerDown22, kPipeA);
    io.post(reg::kFdiRxMisc, kPipeA);
  }
  return DisplayStatus::LinkFailed;
}

DisplayStatus hsw_fdi_disable(const DisplayIo& io) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  io.modify(reg::kFdiRxCtl, reg::kFdiRxEnable, 0, kPipeA);
  io.modify(reg::kDdiBufCtl, reg::kDdiBufCtlEnable, 0, kPortE);
  const DisplayStatus idle = ddi_buffer_idle(io) ? DisplayStatus::Ok : DisplayStatus::Timeout;
  io.write(reg::kPortClkSel, reg::kPortClkSelNone, kPortE);
  io.modify(reg::kFdiRxMisc, kPowerDownMask, kPowerDown22, kPipeA);
  io.modify(reg::kFdiRxCtl, reg::kFdiPcdclk, 0, kPipeA);
  io.modify(reg::kFdiRxCtl, reg::kFdiRxPllEnable, 0, kPipeA);
  return idle;
}

// --- PCH transcoders

DisplayStatus pch_transcoder_copy_timings(const DisplayIo& io, uint8_t pipe, uint8_t pch_transcoder) {
  if (!is_pch_split(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pch_transcoders = io.chip().pch == Pch::IbexPeak ? 2 : (io.chip().pch == Pch::CougarPoint ? 3 : 1);
  if (pipe >= io.map().pipes() || pch_transcoder >= pch_transcoders) [[unlikely]] return DisplayStatus::InvalidArgument;
  struct Pair {
    const reg::Reg& cpu;
    const reg::Reg& pch;
  };
  static constexpr Pair kPairs[] = {
      {reg::kTransHtotal, reg::kPchTransHtotal}, {reg::kTransHblank, reg::kPchTransHblank}, {reg::kTransHsync, reg::kPchTransHsync},
      {reg::kTransVtotal, reg::kPchTransVtotal}, {reg::kTransVblank, reg::kPchTransVblank}, {reg::kTransVsync, reg::kPchTransVsync},
      {reg::kTransVsyncshift, reg::kPchTransVsyncshift},
  };
  for (const Pair& p : kPairs) io.write(p.pch, io.read(p.cpu, pipe), pch_transcoder);
  return DisplayStatus::Ok;
}

DisplayStatus pch_transcoder_set_mn(const DisplayIo& io, uint8_t pch_transcoder, const LinkMN& mn) {
  const Pch pch = io.chip().pch;
  if (pch != Pch::IbexPeak && pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pch_transcoder >= (pch == Pch::IbexPeak ? 2 : 3) || mn.tu == 0 || mn.tu > 64) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kPchTransDataM1, data_m_register(mn), pch_transcoder);
  io.write(reg::kPchTransDataN1, mn.data_n, pch_transcoder);
  io.write(reg::kPchTransLinkM1, mn.link_m, pch_transcoder);
  io.write(reg::kPchTransLinkN1, mn.link_n, pch_transcoder);
  return DisplayStatus::Ok;
}

DisplayStatus pch_transcoder_enable(const DisplayIo& io, uint8_t pipe, const PchTranscoderSettings& settings) {
  const Pch pch = io.chip().pch;
  if (pch != Pch::IbexPeak && pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  const bool fdi_on = (io.read(reg::kFdiTxCtl, pipe) & reg::kFdiTxEnable) != 0 && (io.read(reg::kFdiRxCtl, pipe) & reg::kFdiRxEnable) != 0;
  if (!fdi_on) [[unlikely]] return DisplayStatus::WrongState;
  const uint32_t cpu = io.read(reg::kTransconf, pipe);
  const uint32_t delay = reg::kTransconfFrameStartDelayMask.take(cpu);
  uint32_t conf = io.read(reg::kPchTransconf, pipe);
  if (pch == Pch::CougarPoint) {
    uint32_t chicken = io.read(reg::kTransChicken2, pipe) & ~reg::kTransChicken2FrameStartDelayMask.mask();
    chicken |= reg::kTransChicken2TimingOverride | reg::kTransChicken2FrameStartDelayMask.place(delay);
    io.write(reg::kTransChicken2, chicken, pipe);
  } else {
    conf = (conf & ~(reg::kTransFrameStartDelayMask.mask() | reg::kTransconfBpcMask.mask())) | reg::kTransFrameStartDelayMask.place(delay);
    conf |= settings.hdmi ? reg::kTransconfBpc8 : (cpu & reg::kTransconfBpcMask.mask());
  }
  conf &= ~reg::kTransInterlaceMask.mask();
  if ((cpu & reg::kTransconfInterlaceMaskIlk.mask()) == reg::kTransconfInterlaceIfIdIlk) {
    conf |= (pch == Pch::IbexPeak && settings.sdvo) ? reg::kTransInterlaceLegacyVsyncIbx : reg::kTransInterlaceInterlaced;
  } else {
    conf |= reg::kTransInterlaceProgressive;
  }
  io.write(reg::kPchTransconf, conf | reg::kTransEnable, pipe);
  if (!io.wait(reg::kPchTransconf, reg::kTransStateEnable, reg::kTransStateEnable, kPchTranscoderOnTimeoutUs, 100, pipe)) [[unlikely]] {
    return DisplayStatus::Timeout;
  }
  return DisplayStatus::Ok;
}

DisplayStatus pch_transcoder_disable(const DisplayIo& io, uint8_t pipe) {
  const Pch pch = io.chip().pch;
  if (pch != Pch::IbexPeak && pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.modify(reg::kPchTransconf, reg::kTransEnable, 0, pipe);
  const bool off = io.wait(reg::kPchTransconf, reg::kTransStateEnable, 0, kPchTranscoderOffTimeoutUs, 100, pipe);
  if (pch == Pch::CougarPoint) io.modify(reg::kTransChicken2, reg::kTransChicken2TimingOverride, 0, pipe);
  return off ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus lpt_transcoder_enable(const DisplayIo& io, uint32_t clock_khz, uint32_t* pixel_clock_khz) {
  const Pch pch = io.chip().pch;
  if (!is_ddi(io.platform()) || (pch != Pch::LynxPointH && pch != Pch::LynxPointLp)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if ((io.read(reg::kFdiRxCtl, kPipeA) & reg::kFdiRxEnable) == 0) [[unlikely]] return DisplayStatus::WrongState;
  IclkipDividers dividers;
  if (const DisplayStatus s = iclkip_program(io, clock_khz, &dividers); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (pixel_clock_khz) *pixel_clock_khz = iclkip_clock_khz(dividers);
  if (const DisplayStatus s = pch_transcoder_copy_timings(io, kPipeA, 0); s != DisplayStatus::Ok) [[unlikely]] return s;
  io.modify(reg::kTransChicken2, 0, reg::kTransChicken2TimingOverride, 0);
  const uint32_t cpu = io.read(reg::kTransconf, kTranscoderA);
  const bool interlaced = (cpu & reg::kTransconfInterlaceMaskHsw.mask()) == reg::kTransconfInterlaceIfIdIlk;
  io.write(reg::kPchTransconf, reg::kTransEnable | (interlaced ? reg::kTransInterlaceInterlaced : reg::kTransInterlaceProgressive), 0);
  if (!io.wait(reg::kPchTransconf, reg::kTransStateEnable, reg::kTransStateEnable, kPchTranscoderOnTimeoutUs, 100, 0)) [[unlikely]] {
    return DisplayStatus::Timeout;
  }
  return DisplayStatus::Ok;
}

DisplayStatus lpt_transcoder_disable(const DisplayIo& io) {
  const Pch pch = io.chip().pch;
  if (!is_ddi(io.platform()) || (pch != Pch::LynxPointH && pch != Pch::LynxPointLp)) [[unlikely]] return DisplayStatus::WrongPlatform;
  io.modify(reg::kPchTransconf, reg::kTransEnable, 0, 0);
  const bool off = io.wait(reg::kPchTransconf, reg::kTransStateEnable, 0, kPchTranscoderOffTimeoutUs, 100, 0);
  io.modify(reg::kTransChicken2, reg::kTransChicken2TimingOverride, 0, 0);
  return off ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

}  // namespace hardware::intel_display_legacy
