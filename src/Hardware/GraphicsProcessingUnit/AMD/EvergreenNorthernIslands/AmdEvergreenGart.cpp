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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGart.hpp"
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;

// 9.3 values (the document's "resulting values") and the 15.8 disable values.
constexpr uint32_t kEgL2Cntl = 0x0001C203;
constexpr uint32_t kEgL2Cntl3 = 2u << 6;              // BANK_SELECT(0) | CACHE_UPDATE_MODE(2)
constexpr uint32_t kEgL1Tlb = 0x0016801B;
constexpr uint32_t kEgL2CntlOff = 0x0001C002;         // ENABLE_L2_FRAGMENT_PROCESSING | EFFECTIVE_L2_QUEUE_SIZE(7)
constexpr uint32_t kEgL1TlbOff = (5u << 15) | (5u << 18);
constexpr uint32_t kCaymanMxL1 = 0x0000055B;
constexpr uint32_t kCaymanL2Cntl = 0x0005C603;
constexpr uint32_t kCaymanL2Cntl2 = 0x3;              // INVALIDATE_ALL_L1_TLBS | INVALIDATE_L2_CACHE
constexpr uint32_t kCaymanL2Cntl3 = 0x00130006;
constexpr uint32_t kCaymanMxL1Off = 0x0000001A;       // fragment processing, not-in-system, unmapped pass-through
constexpr uint32_t kCaymanL2CntlOff = 0x0005C600;     // PTE and PDE0 LRU update, queue 7, context-1 identity mode 1
constexpr uint32_t kCaymanL2Cntl3Off = 0x00130000;    // BIGK associativity, BIGK fragment size 6
constexpr uint32_t kContext0Cntl = 0x11;              // ENABLE_CONTEXT | PAGE_TABLE_DEPTH(0) | RANGE_PROTECTION_FAULT_ENABLE_DEFAULT
// VM_CONTEXT1_CNTL: every interrupt/default pair (range 3/4, dummy page 6/7, PDE0 9/10, valid 12/13, read 15/16, write 18/19).
constexpr uint32_t kContext1FaultBits = (3u << 3) | (3u << 6) | (3u << 9) | (3u << 12) | (3u << 15) | (3u << 18);
constexpr uint32_t kUnnamed[] = {0x15D4, 0x15D8, 0x15DC};   // 9.3 Cayman step 3

constexpr uint32_t base_register(uint32_t context) { return eg::kVmContext0PageTableBaseAddr + 4 * context; }
constexpr uint32_t start_register(uint32_t context) { return eg::kVmContext0PageTableStartAddr + 4 * context; }
constexpr uint32_t end_register(uint32_t context) { return eg::kVmContext0PageTableEndAddr + 4 * context; }

bool usable(const GartConfig& c) { return c.table_address != 0 && c.gtt_end > c.gtt_start; }

}  // namespace

void AmdEvergreenGart::write_evergreen_l1(uint32_t value) {
  driver::IRegisterSpace& mmio = hw_.mmio;
  const AmdEvergreenChip& chip = hw_.chip;
  if (chip.fusion()) {
    for (const uint32_t r : {eg::kFusMcVmMdL1Tlb0Cntl, eg::kFusMcVmMdL1Tlb1Cntl, eg::kFusMcVmMdL1Tlb2Cntl}) mmio.write32(r, value);
  } else {
    for (const uint32_t r : {eg::kMcVmMdL1Tlb0Cntl, eg::kMcVmMdL1Tlb1Cntl, eg::kMcVmMdL1Tlb2Cntl}) mmio.write32(r, value);
    if (chip.is(Family::Juniper) || chip.is(Family::Cypress) || chip.is(Family::Hemlock) || chip.is(Family::Barts)) {
      mmio.write32(eg::kMcVmMdL1Tlb3Cntl, value);
    }
  }
  for (const uint32_t r : {eg::kMcVmMbL1Tlb0Cntl, eg::kMcVmMbL1Tlb1Cntl, eg::kMcVmMbL1Tlb2Cntl, eg::kMcVmMbL1Tlb3Cntl}) {
    mmio.write32(r, value);
  }
}

bool AmdEvergreenGart::enable(const GartConfig& config) {
  if (!usable(config)) [[unlikely]] return false;
  if (hw_.chip.cayman_path()) {
    if (config.max_pfn == 0 || config.max_pfn > (uint64_t{1} << 32) || config.vm_block_size < 9 || config.vm_block_size > 24)
        [[unlikely]] {
      return false;
    }
    return enable_cayman(config);
  }
  return enable_evergreen(config);
}

bool AmdEvergreenGart::enable_evergreen(const GartConfig& config) {
  driver::IRegisterSpace& mmio = hw_.mmio;
  // Step 1.
  mmio.write32(eg::kVmL2Cntl, kEgL2Cntl);
  mmio.write32(eg::kVmL2Cntl2, 0);
  mmio.write32(eg::kVmL2Cntl3, kEgL2Cntl3);
  // Step 2.
  write_evergreen_l1(kEgL1Tlb);
  // Step 3.
  mmio.write32(start_register(0), static_cast<uint32_t>(config.gtt_start >> 12));
  mmio.write32(end_register(0), static_cast<uint32_t>(config.gtt_end >> 12));
  mmio.write32(base_register(0), static_cast<uint32_t>(config.table_address >> 12));
  // Steps 4-5.
  mmio.write32(eg::kVmContext0Cntl, kContext0Cntl);
  mmio.write32(eg::kVmContext0ProtectionFaultDefaultAddr, static_cast<uint32_t>(config.dummy_page >> 12));
  mmio.write32(eg::kVmContext1Cntl, 0);
  enabled_ = true;
  // Step 6.
  return flush() == TlbFlush::Ok;
}

bool AmdEvergreenGart::enable_cayman(const GartConfig& config) {
  driver::IRegisterSpace& mmio = hw_.mmio;
  // Steps 1-2.
  mmio.write32(ni::kMcVmMxL1TlbCntl, kCaymanMxL1);
  mmio.write32(ni::kVmL2Cntl, kCaymanL2Cntl);
  mmio.write32(ni::kVmL2Cntl2, kCaymanL2Cntl2);
  mmio.write32(ni::kVmL2Cntl3, kCaymanL2Cntl3);
  // Step 3.
  mmio.write32(start_register(0), static_cast<uint32_t>(config.gtt_start >> 12));
  mmio.write32(end_register(0), static_cast<uint32_t>(config.gtt_end >> 12));
  mmio.write32(base_register(0), static_cast<uint32_t>(config.table_address >> 12));
  mmio.write32(eg::kVmContext0ProtectionFaultDefaultAddr, static_cast<uint32_t>(config.dummy_page >> 12));
  mmio.write32(ni::kVmContext0Cntl2, 0);
  mmio.write32(eg::kVmContext0Cntl, kContext0Cntl);
  for (const uint32_t r : kUnnamed) mmio.write32(r, 0);
  // Step 4: an unused context points at the GART table until a disable has saved its own base.
  const uint32_t table = static_cast<uint32_t>(config.table_address >> 12);
  for (uint32_t i = 1; i < 8; ++i) {
    mmio.write32(start_register(i), 0);
    mmio.write32(end_register(i), static_cast<uint32_t>(config.max_pfn - 1));
    mmio.write32(base_register(i), bases_saved_ ? saved_bases_[i] : table);
  }
  // Step 5.
  mmio.write32(ni::kVmContext1ProtectionFaultDefaultAddr, static_cast<uint32_t>(config.dummy_page >> 12));
  mmio.write32(ni::kVmContext1Cntl2, 4);
  mmio.write32(ni::kVmContext1Cntl, 1u | (1u << 1) | ((config.vm_block_size - 9) << 24) | kContext1FaultBits);
  enabled_ = true;
  // Step 6.
  return flush() == TlbFlush::Ok;
}

TlbFlush AmdEvergreenGart::flush(uint32_t contexts) {
  driver::IRegisterSpace& mmio = hw_.mmio;
  mmio.write32(eg::kHdpMemCoherencyFlushCntl, 1);
  if (hw_.chip.cayman_path()) {
    mmio.write32(ni::kVmInvalidateRequest, contexts & 0xFF);
    return TlbFlush::Ok;
  }
  mmio.write32(eg::kVmContext0RequestResponse, eg::kVmContext0RequestResponse_RequestType.place(1));
  uint32_t last = 0;
  // Poll until RESPONSE_TYPE is non-zero (poll32 tests for equality, so the condition is written out).
  const bool done = driver::IRegisterSpace::poll(hw_.time, defs::kUsecTimeout, 1, [&] {
    last = mmio.read32(eg::kVmContext0RequestResponse);
    return (last & eg::kVmContext0RequestResponse_ResponseTypeMask) != 0;
  });
  if (!done) [[unlikely]] return TlbFlush::TimedOut;
  return ((last & eg::kVmContext0RequestResponse_ResponseTypeMask) >> 4) == 2 ? TlbFlush::Failed : TlbFlush::Ok;
}

void AmdEvergreenGart::disable() {
  driver::IRegisterSpace& mmio = hw_.mmio;
  if (hw_.chip.cayman_path()) {
    for (uint32_t i = 1; i < 8; ++i) saved_bases_[i] = mmio.read32(base_register(i));
    bases_saved_ = true;
    mmio.write32(eg::kVmContext0Cntl, 0);
    mmio.write32(eg::kVmContext1Cntl, 0);
    mmio.write32(ni::kMcVmMxL1TlbCntl, kCaymanMxL1Off);
    mmio.write32(ni::kVmL2Cntl, kCaymanL2CntlOff);
    mmio.write32(ni::kVmL2Cntl2, 0);
    mmio.write32(ni::kVmL2Cntl3, kCaymanL2Cntl3Off);
  } else {
    mmio.write32(eg::kVmContext0Cntl, 0);
    mmio.write32(eg::kVmContext1Cntl, 0);
    mmio.write32(eg::kVmL2Cntl, kEgL2CntlOff);
    mmio.write32(eg::kVmL2Cntl2, 0);
    mmio.write32(eg::kVmL2Cntl3, kEgL2Cntl3);
    write_evergreen_l1(kEgL1TlbOff);
  }
  enabled_ = false;
}

}  // namespace hardware::amd_evergreen
