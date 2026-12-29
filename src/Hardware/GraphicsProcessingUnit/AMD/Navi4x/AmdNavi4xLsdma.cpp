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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xLsdma.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t kIdleMask = reg::kLsdmaPioStatus_PioIdle.mask() | reg::kLsdmaPioStatus_PioFifoEmpty.mask();

// An address range [address, address + bytes) inside the GPU address space; bytes > 0.
constexpr bool range_ok(uint64_t address, uint64_t bytes) {
  return bytes != 0 && address < kLsdmaAddressLimit && bytes <= kLsdmaAddressLimit - address;
}

}  // namespace

const char* lsdma_status_name(LsdmaStatus status) {
  switch (status) {
    case LsdmaStatus::kOk: return "ok";
    case LsdmaStatus::kAbsent: return "no LSDMA 7.0";
    case LsdmaStatus::kBadArgument: return "bad argument";
    case LsdmaStatus::kBusy: return "engine busy";
    case LsdmaStatus::kTimeout: return "time-out";
    case LsdmaStatus::kHardwareError: return "error reported";
  }
  return "?";
}

uint32_t lsdma_error_mask() {
  return reg::kLsdmaPioStatus_ErrorInvalidAddr.mask() | reg::kLsdmaPioStatus_ErrorZeroCount.mask() |
         reg::kLsdmaPioStatus_ErrorDramEcc.mask() | reg::kLsdmaPioStatus_ErrorSramEcc.mask() |
         reg::kLsdmaPioStatus_ErrorWrretNackGenErr.mask() | reg::kLsdmaPioStatus_ErrorRdretNackGenErr.mask() |
         reg::kLsdmaPioStatus_ErrorWrretNackPrt.mask() | reg::kLsdmaPioStatus_ErrorRdretNackPrt.mask();
}

bool AmdNavi4xLsdma::present() const {
  return mmio_.has(reg::kLsdmaPioStatus) && version_.major == 7 && version_.minor == 0;
}

LsdmaResult AmdNavi4xLsdma::copy(uint64_t destination, uint64_t source, uint64_t bytes, uint64_t piece_timeout_us) {
  LsdmaResult r;
  if (!present()) [[unlikely]] {
    r.status = LsdmaStatus::kAbsent;
    return r;
  }
  if (!range_ok(destination, bytes) || !range_ok(source, bytes)) [[unlikely]] {
    r.status = LsdmaStatus::kBadArgument;
    return r;
  }
  // Both ranges are inside 2^48, so the sums cannot wrap.
  const bool overlap = destination < source + bytes && source < destination + bytes;
  if (overlap) [[unlikely]] {
    r.status = LsdmaStatus::kBadArgument;
    return r;
  }
  return run(destination, source, 0, bytes, false, piece_timeout_us);
}

LsdmaResult AmdNavi4xLsdma::fill(uint64_t destination, uint32_t pattern, uint64_t bytes, uint64_t piece_timeout_us) {
  LsdmaResult r;
  if (!present()) [[unlikely]] {
    r.status = LsdmaStatus::kAbsent;
    return r;
  }
  if (!range_ok(destination, bytes) || ((destination | bytes) & 3) != 0) [[unlikely]] {
    r.status = LsdmaStatus::kBadArgument;
    return r;
  }
  return run(destination, 0, pattern, bytes, true, piece_timeout_us);
}

LsdmaResult AmdNavi4xLsdma::run(uint64_t destination, uint64_t source, uint32_t pattern, uint64_t bytes, bool fill, uint64_t timeout_us) {
  LsdmaResult r;
  kernel::ScopedMutex guard(lock_);
  // A previous user (firmware, a driver before this one) may have left an operation running: wait for it, but do not start on top of it.
  if (!mmio_.poll(reg::kLsdmaPioStatus, kIdleMask, kIdleMask, timeout_us, &r.pio_status)) [[unlikely]] {
    r.status = LsdmaStatus::kBusy;
    return r;
  }
  const uint32_t errors = lsdma_error_mask();
  while (r.bytes_done < bytes) {
    const uint64_t left = bytes - r.bytes_done;
    const uint64_t piece = left < kLsdmaMaxPiece ? left : kLsdmaMaxPiece;
    const uint64_t dst = destination + r.bytes_done;
    // Step 1 (copy) / the fill: the addresses (a fill has no source), the pattern, PIO_CONTROL 0.
    if (fill) {
      mmio_.write(reg::kLsdmaPioConstfillData, pattern);
    } else {
      const uint64_t src = source + r.bytes_done;
      mmio_.write(reg::kLsdmaPioSrcAddrLo, static_cast<uint32_t>(src));
      mmio_.write(reg::kLsdmaPioSrcAddrHi, static_cast<uint32_t>(src >> 32));
    }
    mmio_.write(reg::kLsdmaPioDstAddrLo, static_cast<uint32_t>(dst));
    mmio_.write(reg::kLsdmaPioDstAddrHi, static_cast<uint32_t>(dst >> 32));
    mmio_.write(reg::kLsdmaPioControl, 0);
    // Step 2: the command starts the operation. Locations, increments and overlap control are 0; CONSTANT_FILL for a fill.
    const uint32_t command = reg::kLsdmaPioCommand_ByteCount.place(static_cast<uint32_t>(piece)) |
                             reg::kLsdmaPioCommand_ConstantFill.place(fill ? 1u : 0u);
    mmio_.write(reg::kLsdmaPioCommand, command);
    // Step 3: PIO_IDLE and PIO_FIFO_EMPTY both set.
    if (!mmio_.poll(reg::kLsdmaPioStatus, kIdleMask, kIdleMask, timeout_us, &r.pio_status)) [[unlikely]] {
      r.status = LsdmaStatus::kTimeout;
      return r;
    }
    if ((r.pio_status & errors) != 0) [[unlikely]] {
      r.status = LsdmaStatus::kHardwareError;
      return r;
    }
    r.bytes_done += piece;
  }
  return r;
}

void AmdNavi4xLsdma::set_memory_power(bool enable) {
  if (!mmio_.has(reg::kLsdmaMemPowerCtrl) || version_.major != 7 || version_.minor != 0) return;
  mmio_.update_if_changed(reg::kLsdmaMemPowerCtrl, reg::kLsdmaMemPowerCtrl_MemPowerCtrlEn.mask(),
                          reg::kLsdmaMemPowerCtrl_MemPowerCtrlEn.place(enable ? 1u : 0u));
}

}  // namespace hardware::amd_navi4x
