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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;
constexpr uint32_t kGpuPageBytes = 4096;
constexpr uint64_t kSoftResetDelayUs = 15000, kRptrDelayUs = 1000;

uint32_t log2_of(uint32_t power_of_two) { return 31u - static_cast<uint32_t>(__builtin_clz(power_of_two)); }

bool ring_size_ok(uint32_t bytes) {
  // RB_BUFSZ is 6 bits, but the ring layer needs at least one GPU page: 4 KiB .. 2^31 (a power of two).
  return bytes >= kGpuPageBytes && (bytes & (bytes - 1)) == 0;
}

ArrayView<const uint32_t> default_state(const AmdEvergreenChip& chip) {
  return chip.cayman_path() ? ArrayView<const uint32_t>(tables::kCaymanDefaultState) : ArrayView<const uint32_t>(tables::kEvergreenDefaultState);
}

void soft_reset_cp(driver::IRegisterSpace& mmio, driver::ITimeSource& time) {
  const uint32_t bits = eg::kGrbmSoftReset_SoftResetCp.mask() | eg::kGrbmSoftReset_SoftResetPa.mask() |
                        eg::kGrbmSoftReset_SoftResetSh.mask() | eg::kGrbmSoftReset_SoftResetVgt.mask() |
                        eg::kGrbmSoftReset_SoftResetSpi.mask() | eg::kGrbmSoftReset_SoftResetSx.mask();
  mmio.write32(eg::kGrbmSoftReset, bits);
  (void)mmio.read32(eg::kGrbmSoftReset);   // posting read (6.2)
  time.delay_us(kSoftResetDelayUs);
  mmio.write32(eg::kGrbmSoftReset, 0);
  (void)mmio.read32(eg::kGrbmSoftReset);
}

constexpr uint32_t kEvergreenExtras[] = {
    pm4::type3(pm4::kSetCtlConst, 3),   0,          0,          0,            // SQ_VTX_BASE_VTX_LOC, SQ_VTX_START_INST_LOC
    pm4::type3(pm4::kSetCtlConst, 4),   0xBC4,      0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    pm4::type3(pm4::kSetContextReg, 3), 0x316,      0xE,        0x10,         // VGT_VERTEX_REUSE_BLOCK_CNTL, VGT_OUT_DEALLOC_CNTL
};
static_assert(kEvergreenExtras[0] == 0xC0026F00 && kEvergreenExtras[4] == 0xC0036F00 && kEvergreenExtras[9] == 0xC0026900);

}  // namespace

uint32_t cp_ring_control(uint32_t ring_bytes) {
  return (log2_of(kGpuPageBytes / 8) << eg::kCpRbCntl_RbBlkszShift) | (log2_of(ring_bytes / 8) << eg::kCpRbCntl_RbBufszShift);
}

bool cp_resume(AmdEvergreenHardware& hw, const CpRings& rings) {
  const bool cayman = hw.chip.cayman_path();
  const uint32_t count = cayman ? 3 : 1;
  for (uint32_t i = 0; i < count; ++i) {
    if (!ring_size_ok(rings.ring_bytes[i]) || (rings.ring_address[i] & 0xFF) != 0) [[unlikely]] return false;
  }
  if ((rings.writeback_address & 0xFF) != 0) [[unlikely]] return false;
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint64_t rptr_wb = rings.writeback_address + wb::kCpRptr;
  const uint32_t rptr_low = static_cast<uint32_t>(rptr_wb) & 0xFFFFFFFCu, rptr_high = static_cast<uint32_t>(rptr_wb >> 32) & 0xFF;
  const uint32_t swap = kBigEndianHost ? eg::kCpRbCntl_BufSwap32bit.mask() : 0;
  const uint32_t wr_ena = eg::kCpRbCntl_RbRptrWrEna.mask();

  // Step 1.
  soft_reset_cp(mmio, hw.time);
  if (!cayman) {
    // Step 2.
    uint32_t cntl = cp_ring_control(rings.ring_bytes[0]) | swap;
    mmio.write32(eg::kCpRbCntl, cntl);
    // Step 3.
    mmio.write32(eg::kCpSemWaitTimer, 0);
    mmio.write32(eg::kCpSemIncompleteTimerCntl, 0);
    mmio.write32(eg::kCpRbWptrDelay, 0);
    // Step 4.
    mmio.write32(eg::kCpRbCntl, cntl | wr_ena);
    mmio.write32(eg::kCpRbRptrWr, 0);
    mmio.write32(eg::kCpRbWptr, 0);
    // Step 5.
    mmio.write32(eg::kCpRbRptrAddr, rptr_low);
    mmio.write32(eg::kCpRbRptrAddrHi, rptr_high);
    mmio.write32(eg::kScratchAddr, static_cast<uint32_t>(rings.writeback_address >> 8));
    if (rings.writeback) {
      mmio.write32(eg::kScratchUmsk, 0xFF);
    } else {
      cntl |= eg::kCpRbCntl_RbNoUpdate.mask();
      mmio.write32(eg::kScratchUmsk, 0);
    }
    // Step 6.
    hw.time.delay_us(kRptrDelayUs);
    mmio.write32(eg::kCpRbCntl, cntl);
    // Step 7.
    mmio.write32(eg::kCpRbBase, static_cast<uint32_t>(rings.ring_address[0] >> 8));
    mmio.write32(eg::kCpDebug, (1u << 27) | (1u << 28));
    return true;
  }
  constexpr uint32_t kCntl[3] = {ni::kCpRb0Cntl, ni::kCpRb1Cntl, ni::kCpRb2Cntl};
  constexpr uint32_t kRptrAddr[3] = {ni::kCpRb0RptrAddr, ni::kCpRb1RptrAddr, ni::kCpRb2RptrAddr};
  constexpr uint32_t kRptrAddrHi[3] = {ni::kCpRb0RptrAddrHi, ni::kCpRb1RptrAddrHi, ni::kCpRb2RptrAddrHi};
  constexpr uint32_t kBase[3] = {ni::kCpRb0Base, ni::kCpRb1Base, ni::kCpRb2Base};
  constexpr uint32_t kRptr[3] = {ni::kCpRb0Rptr, ni::kCpRb1Rptr, ni::kCpRb2Rptr};
  constexpr uint32_t kWptr[3] = {ni::kCpRb0Wptr, ni::kCpRb1Wptr, ni::kCpRb2Wptr};
  mmio.write32(ni::kCpSemWaitTimer, 0);
  mmio.write32(ni::kCpSemIncompleteTimerCntl, 0);
  mmio.write32(ni::kCpRbWptrDelay, 0);
  mmio.write32(ni::kCpDebug, 1u << 27);
  mmio.write32(ni::kScratchAddr, static_cast<uint32_t>(rings.writeback_address >> 8));
  mmio.write32(ni::kScratchUmsk, 0xFF);
  uint32_t cntl[3] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    cntl[i] = cp_ring_control(rings.ring_bytes[i]) | swap;
    mmio.write32(kCntl[i], cntl[i]);
    mmio.write32(kRptrAddr[i], rptr_low);
    mmio.write32(kRptrAddrHi[i], rptr_high);
  }
  for (uint32_t i = 0; i < 3; ++i) mmio.write32(kBase[i], static_cast<uint32_t>(rings.ring_address[i] >> 8));
  for (uint32_t i = 0; i < 3; ++i) {
    mmio.write32(kCntl[i], cntl[i] | wr_ena);
    mmio.write32(kRptr[i], 0);
    mmio.write32(kWptr[i], 0);
    hw.time.delay_us(kRptrDelayUs);
    mmio.write32(kCntl[i], cntl[i]);
  }
  return true;
}

uint32_t cp_start_init_words() { return 7; }

uint32_t cp_start_state_words(const AmdEvergreenChip& chip) {
  const uint32_t extras = chip.cayman_path() ? 0 : static_cast<uint32_t>(ArrayView<const uint32_t>(kEvergreenExtras).size());
  return 2 + static_cast<uint32_t>(default_state(chip).size()) + 2 + 2 + extras;
}

bool cp_start(AmdEvergreenHardware& hw, amd_radeon::AmdRadeonRing& gfx) {
  const AmdEvergreenChip& chip = hw.chip;
  // Step 1.
  if (gfx.try_allocate(cp_start_init_words()) != amd_radeon::RingStatus::Ok) [[unlikely]] return false;
  gfx.write(pm4::type3(pm4::kMeInitialize, 6));
  gfx.write(0x1);
  gfx.write(0x0);
  gfx.write(uint32_t{chip.config().hw_contexts} - 1);
  gfx.write(pm4::kMeInitializeDeviceId1);
  gfx.write(0);
  gfx.write(0);
  gfx.commit(false);
  // Step 2.
  hw.mmio.write32(eg::kCpMeCntl, chip.cayman_path() ? 0 : 0xFF);
  // Steps 3-4.
  if (gfx.try_allocate(cp_start_state_words(chip)) != amd_radeon::RingStatus::Ok) [[unlikely]] return false;
  gfx.write(pm4::type3(pm4::kPreambleCntl, 1));
  gfx.write(pm4::kPreambleBeginClearState);
  for (const uint32_t word : default_state(chip)) gfx.write(word);
  gfx.write(pm4::type3(pm4::kPreambleCntl, 1));
  gfx.write(pm4::kPreambleEndClearState);
  gfx.write(pm4::type3(pm4::kClearState, 1));
  gfx.write(0);
  if (!chip.cayman_path()) {
    for (const uint32_t word : kEvergreenExtras) gfx.write(word);
  }
  gfx.commit(false);
  return true;
}

}  // namespace hardware::amd_evergreen
