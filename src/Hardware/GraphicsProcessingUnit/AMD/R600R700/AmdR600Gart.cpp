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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

constexpr uint32_t kEntryBytes = 8;
constexpr uint32_t kVmContexts = 7;
constexpr uint32_t kResponsePending = 0, kResponseFailed = 2;

// 9.3 step 2, R6xx: the common L1 TLB value t.
constexpr uint32_t kR6Tlb = r6::kMcVmL1TlbMcbRdUvdCntl_EnableL1Tlb.mask() | r6::kMcVmL1TlbMcbRdUvdCntl_EnableL1FragmentProcessing.mask() |
                            r6::kMcVmL1TlbMcbRdUvdCntl_SystemAccessModeNotInSys |
                            r6::kMcVmL1TlbMcbRdUvdCntl_EffectiveL1TlbSize.place(5) |
                            r6::kMcVmL1TlbMcbRdUvdCntl_EffectiveL1QueueSize.place(5) |
                            r6::kMcVmL1TlbMcbRdUvdCntl_EnableWaitL2Query.mask();
constexpr uint32_t kR6TlbSizes = r6::kMcVmL1TlbMcbRdUvdCntl_EffectiveL1TlbSize.place(5) |
                                 r6::kMcVmL1TlbMcbRdUvdCntl_EffectiveL1QueueSize.place(5);
// 9.3, R7xx: t.
constexpr uint32_t kR7Tlb = r7::kMcVmMbL1Tlb3Cntl_EnableL1Tlb.mask() | r7::kMcVmMbL1Tlb3Cntl_EnableL1FragmentProcessing.mask() |
                            r7::kMcVmMbL1Tlb3Cntl_SystemAccessModeNotInSys |
                            r7::kMcVmMbL1Tlb3Cntl_SystemApertureUnmappedAccessPassThru |
                            r7::kMcVmMbL1Tlb3Cntl_EffectiveL1TlbSize.place(5) | r7::kMcVmMbL1Tlb3Cntl_EffectiveL1QueueSize.place(5);
constexpr uint32_t kR7TlbSizes = r7::kMcVmMbL1Tlb3Cntl_EffectiveL1TlbSize.place(5) | r7::kMcVmMbL1Tlb3Cntl_EffectiveL1QueueSize.place(5);

// The R6xx L1 TLB registers of 9.3 step 2, in the document's order, with what is added to t.
struct TlbWrite {
  uint32_t reg;
  uint32_t extra;
};
constexpr TlbWrite kR6TlbRegisters[] = {
    {r6::kMcVmL1TlbMcbRdSysCntl, 0},
    {r6::kMcVmL1TlbMcbWrSysCntl, 0},
    {r6::kMcVmL1TlbMcbRdGfxCntl, 0},
    {r6::kMcVmL1TlbMcbWrGfxCntl, 0},
    {r6::kMcVmL1TlbMcbRdPdmaCntl, 0},
    {r6::kMcVmL1TlbMcbWrPdmaCntl, 0},
    {r6::kMcVmL1TlbMcbRdUvdCntl, 0},
    {r6::kMcVmL1TlbMcbWrUvdCntl, 0},
    {r6::kMcVmL1TlbMcbWrHdpCntl, 0},
    {r6::kMcVmL1TlbMcbRdHdpCntl, r6::kMcVmL1TlbMcbRdUvdCntl_EnableL1StrictOrdering.mask()},
    {r6::kMcVmL1TlbMcbRdSemCntl, r6::kMcVmL1TlbMcbRdUvdCntl_EnableSemaphoreMode.mask()},
    {r6::kMcVmL1TlbMcbWrSemCntl, r6::kMcVmL1TlbMcbRdUvdCntl_EnableSemaphoreMode.mask()},
    {r6::kMcVmL1TlbMcdRdACntl, 0},
    {r6::kMcVmL1TlbMcdWrACntl, 0},
    {r6::kMcVmL1TlbMcdRdBCntl, 0},
    {r6::kMcVmL1TlbMcdWrBCntl, 0},
};

}  // namespace

const char* gart_status_name(AmdR600GartStatus status) {
  switch (status) {
    case AmdR600GartStatus::Ok: return "ok";
    case AmdR600GartStatus::OutOfMemory: return "out of memory";
    case AmdR600GartStatus::BadRange: return "bad GART range";
    case AmdR600GartStatus::NotReady: return "GART not set up";
    case AmdR600GartStatus::FlushTimeout: return "GART TLB flush timed out";
    case AmdR600GartStatus::FlushFailed: return "GART TLB flush failed";
    case AmdR600GartStatus::DeviceLost: return "device lost during the GART TLB flush";
  }
  return "unknown";
}

uint64_t AmdR600Gart::encode(uint64_t bus, uint32_t flags) { return amd_radeon::r600_pte(bus, flags, true, amd_radeon::pte::kFragment4K); }

AmdR600GartStatus AmdR600Gart::init(driver::IRegisterSpace& table, uint64_t table_mc, uint64_t gtt_start, uint64_t gtt_bytes,
                                    uint64_t dummy_bus, uint64_t fault_page) {
  kernel::ScopedMutex guard(lock_);
  const uint64_t pages = gtt_bytes / kGartPageBytes;
  const bool aligned = ((table_mc | gtt_start | gtt_bytes | dummy_bus | fault_page) & (kGartPageBytes - 1)) == 0;
  const uint64_t mc_limit = uint64_t{1} << AmdR600Chip::kMcAddressBits;
  if (!aligned || pages == 0 || gtt_start >= mc_limit || gtt_bytes > mc_limit - gtt_start || pages > table.length() / kEntryBytes ||
      table_mc >= mc_limit) [[unlikely]] {
    return AmdR600GartStatus::BadRange;
  }
  if (!shadow_.resize(pages)) [[unlikely]] return AmdR600GartStatus::OutOfMemory;
  table_ = &table;
  table_mc_ = table_mc;
  gtt_start_ = gtt_start;
  fault_page_ = fault_page;
  entries_ = static_cast<uint32_t>(pages);
  dummy_entry_ = encode(dummy_bus, 0);   // 9.3: only the system bit (not valid, not readable, not writable)
  uint32_t index = 0;
  for (uint64_t& entry : shadow_.view()) {
    entry = dummy_entry_;
    write_entry(index++, entry);
  }
  return AmdR600GartStatus::Ok;
}

void AmdR600Gart::write_entry(uint32_t index, uint64_t entry) { table_->write64_split(uint64_t{index} * kEntryBytes, entry); }

void AmdR600Gart::program_enable() {
  const AmdR600Chip& chip = mmio_.chip();
  const AmdR600GenerationRegisters& regs = generation_registers(chip.generation());
  if (chip.r7xx()) {
    mmio_.write(r7::kVmL2Cntl, r7::kVmL2Cntl_EnableL2Cache.mask() | r7::kVmL2Cntl_EnableL2FragmentProcessing.mask() |
                                   r7::kVmL2Cntl_EnableL2PteCacheLruUpdateByWrite.mask() | r7::kVmL2Cntl_EffectiveL2QueueSize.place(7));
    mmio_.write(r7::kVmL2Cntl2, 0);
    mmio_.write(r7::kVmL2Cntl3, r7::kVmL2Cntl3_BankSelect.place(0) | r7::kVmL2Cntl3_CacheUpdateMode.place(2));
    mmio_.write(r7::kMcVmMdL1Tlb0Cntl, kR7Tlb);
    mmio_.write(r7::kMcVmMdL1Tlb1Cntl, kR7Tlb);
    mmio_.write(r7::kMcVmMdL1Tlb2Cntl, kR7Tlb);
    if (chip.is(Family::RV740)) mmio_.write(r7::kMcVmMdL1Tlb3Cntl, kR7Tlb);
    mmio_.write(r7::kMcVmMbL1Tlb0Cntl, kR7Tlb);
    mmio_.write(r7::kMcVmMbL1Tlb1Cntl, kR7Tlb);
    mmio_.write(r7::kMcVmMbL1Tlb2Cntl, kR7Tlb);
    mmio_.write(r7::kMcVmMbL1Tlb3Cntl, kR7Tlb);
  } else {
    mmio_.write(r6::kVmL2Cntl, r6::kVmL2Cntl_EnableL2Cache.mask() | r6::kVmL2Cntl_EnableL2FragmentProcessing.mask() |
                                   r6::kVmL2Cntl_EnableL2PteCacheLruUpdateByWrite.mask() | r6::kVmL2Cntl_EffectiveL2QueueSize.place(7));
    mmio_.write(r6::kVmL2Cntl2, 0);
    mmio_.write(r6::kVmL2Cntl3, r6::kVmL2Cntl3_BankSelect_0.place(0) | r6::kVmL2Cntl3_BankSelect_1.place(1));
    for (const TlbWrite& tlb : kR6TlbRegisters) mmio_.write(tlb.reg, kR6Tlb | tlb.extra);
  }
  const uint64_t gtt_end = gtt_start_ + uint64_t{entries_} * kGartPageBytes - 1;
  mmio_.write(regs.vm_context0_table_start, static_cast<uint32_t>(gtt_start_ >> 12));
  mmio_.write(regs.vm_context0_table_end, static_cast<uint32_t>(gtt_end >> 12));
  mmio_.write(regs.vm_context0_table_base, static_cast<uint32_t>(table_mc_ >> 12));
  mmio_.write(r6::kVmContext0Cntl, r6::kVmContext0Cntl_EnableContext.mask() | r6::kVmContext0Cntl_PageTableDepth.place(0) |
                                       r6::kVmContext0Cntl_RangeProtectionFaultEnableDefault.mask());
  mmio_.write(regs.vm_context0_fault_default, static_cast<uint32_t>(fault_page_ >> 12));
  for (uint32_t context = 1; context < kVmContexts; ++context) mmio_.write(r6::kVmContext0Cntl + 4 * context, 0);
}

AmdR600GartStatus AmdR600Gart::enable() {
  kernel::ScopedMutex guard(lock_);
  if (!table_) [[unlikely]] return AmdR600GartStatus::NotReady;
  uint32_t index = 0;
  for (uint64_t entry : shadow_.view()) write_entry(index++, entry);   // the table may have been lost (resume, reset)
  program_enable();
  enabled_ = true;
  return flush_locked();
}

void AmdR600Gart::disable() {
  kernel::ScopedMutex guard(lock_);
  const AmdR600Chip& chip = mmio_.chip();
  for (uint32_t context = 0; context < kVmContexts; ++context) mmio_.write(r6::kVmContext0Cntl + 4 * context, 0);
  if (chip.r7xx()) {
    mmio_.write(r7::kVmL2Cntl, r7::kVmL2Cntl_EnableL2FragmentProcessing.mask() | r7::kVmL2Cntl_EffectiveL2QueueSize.place(7));
    mmio_.write(r7::kMcVmMdL1Tlb0Cntl, kR7TlbSizes);
    mmio_.write(r7::kMcVmMdL1Tlb1Cntl, kR7TlbSizes);
    mmio_.write(r7::kMcVmMdL1Tlb2Cntl, kR7TlbSizes);
    if (chip.is(Family::RV740)) mmio_.write(r7::kMcVmMdL1Tlb3Cntl, kR7TlbSizes);
    mmio_.write(r7::kMcVmMbL1Tlb0Cntl, kR7TlbSizes);
    mmio_.write(r7::kMcVmMbL1Tlb1Cntl, kR7TlbSizes);
    mmio_.write(r7::kMcVmMbL1Tlb2Cntl, kR7TlbSizes);
    mmio_.write(r7::kMcVmMbL1Tlb3Cntl, kR7TlbSizes);
  } else {
    mmio_.write(r6::kVmL2Cntl, r6::kVmL2Cntl_EnableL2FragmentProcessing.mask() | r6::kVmL2Cntl_EffectiveL2QueueSize.place(7));
    for (const TlbWrite& tlb : kR6TlbRegisters) mmio_.write(tlb.reg, kR6TlbSizes);
  }
  enabled_ = false;
}

AmdR600GartStatus AmdR600Gart::range(uint64_t gtt_offset, uint64_t count, uint32_t* first) const {
  if (!table_) [[unlikely]] return AmdR600GartStatus::NotReady;
  if ((gtt_offset & (kGartPageBytes - 1)) != 0) [[unlikely]] return AmdR600GartStatus::BadRange;
  const uint64_t start = gtt_offset / kGartPageBytes;
  if (start > entries_ || count > entries_ - start) [[unlikely]] return AmdR600GartStatus::BadRange;
  *first = static_cast<uint32_t>(start);
  return AmdR600GartStatus::Ok;
}

AmdR600GartStatus AmdR600Gart::bind(uint64_t gtt_offset, ArrayView<const uint64_t> pages, uint32_t flags) {
  kernel::ScopedMutex guard(lock_);
  uint32_t index = 0;
  const AmdR600GartStatus status = range(gtt_offset, pages.size(), &index);
  if (status != AmdR600GartStatus::Ok) [[unlikely]] return status;
  const uint32_t bits = mmio_.chip().dma_address_bits();
  const uint64_t limit = uint64_t{1} << bits;
  for (uint64_t page : pages) {
    if ((page & (kGartPageBytes - 1)) != 0 || page >= limit) [[unlikely]] return AmdR600GartStatus::BadRange;
  }
  for (uint64_t page : pages) {
    const uint64_t entry = encode(page, flags);
    shadow_[index] = entry;
    write_entry(index++, entry);
  }
  return enabled_ ? flush_locked() : AmdR600GartStatus::Ok;
}

AmdR600GartStatus AmdR600Gart::unbind(uint64_t gtt_offset, uint64_t count) {
  kernel::ScopedMutex guard(lock_);
  uint32_t index = 0;
  const AmdR600GartStatus status = range(gtt_offset, count, &index);
  if (status != AmdR600GartStatus::Ok) [[unlikely]] return status;
  for (uint64_t i = 0; i < count; ++i) {
    shadow_[index] = dummy_entry_;
    write_entry(index++, dummy_entry_);
  }
  return enabled_ ? flush_locked() : AmdR600GartStatus::Ok;
}

AmdR600GartStatus AmdR600Gart::flush() {
  kernel::ScopedMutex guard(lock_);
  if (!table_) [[unlikely]] return AmdR600GartStatus::NotReady;
  return flush_locked();
}

AmdR600GartStatus AmdR600Gart::flush_locked() {
  const AmdR600Chip& chip = mmio_.chip();
  // Step 1: the HDP, so that the table writes made through BAR 0 have landed.
  if (chip.r7xx() && !chip.agp()) {
    mmio_.write(r6::kHdpDebug1, 0);
    (void)table_->read32(0);   // HDP_MEM_COHERENCY_FLUSH_CNTL is unreliable here: read a word of the table back instead
  } else {
    mmio_.write(r6::kHdpMemCoherencyFlushCntl, 1);
  }
  const uint64_t gtt_end = gtt_start_ + uint64_t{entries_} * kGartPageBytes - 1;   // inclusive, as the document's gtt_end
  mmio_.write(r6::kVmContext0InvalidationLowAddr, static_cast<uint32_t>(gtt_start_ >> 12));
  mmio_.write(r6::kVmContext0InvalidationHighAddr, static_cast<uint32_t>((gtt_end - 1) >> 12));
  mmio_.write(r6::kVmContext0RequestResponse, r6::kVmContext0RequestResponse_RequestType.place(1));
  uint32_t raw = 0;
  const bool answered = driver::IRegisterSpace::poll(mmio_.time(), kGartFlushTimeoutUs, 1, [&] {
    raw = mmio_.read(r6::kVmContext0RequestResponse);
    return r6::kVmContext0RequestResponse_ResponseTypeMask.take(raw) != kResponsePending;
  });
  if (!answered) [[unlikely]] return AmdR600GartStatus::FlushTimeout;
  if (raw == 0xFFFFFFFFu) [[unlikely]] return AmdR600GartStatus::DeviceLost;   // all-ones: not an answer
  const uint32_t response = r6::kVmContext0RequestResponse_ResponseTypeMask.take(raw);
  if (response == kResponseFailed) [[unlikely]] return AmdR600GartStatus::FlushFailed;
  return AmdR600GartStatus::Ok;
}

uint64_t AmdR600Gart::shadow_entry(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= entries_) return 0;
  return shadow_.view()[index];
}

}  // namespace hardware::amd_r600
