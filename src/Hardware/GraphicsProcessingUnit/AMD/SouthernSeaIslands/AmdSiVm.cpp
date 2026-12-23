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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// 7.5 step 1.
constexpr uint32_t kL1TlbValue = (0xAu << 7) | g6::kMcVmMxL1TlbCntl_EnableL1Tlb.mask() | g6::kMcVmMxL1TlbCntl_EnableL1FragmentProcessing.mask() |
                                 g6::kMcVmMxL1TlbCntl_SystemAccessModeNotInSys | g6::kMcVmMxL1TlbCntl_EnableAdvancedDriverModel.mask() |
                                 g6::kMcVmMxL1TlbCntl_SystemApertureUnmappedAccessPassThru;
// Step 2.
constexpr uint32_t kL2Value = g6::kVmL2Cntl_EnableL2Cache.mask() | g6::kVmL2Cntl_EnableL2FragmentProcessing.mask() |
                              g6::kVmL2Cntl_EnableL2PteCacheLruUpdateByWrite.mask() | g6::kVmL2Cntl_EnableL2Pde0CacheLruUpdateByWrite.mask() |
                              g6::kVmL2Cntl_EffectiveL2QueueSize.place(7) | g6::kVmL2Cntl_Context1IdentityAccessMode.place(1);
// Step 3.
constexpr uint32_t kL2Cntl2Value = g6::kVmL2Cntl2_InvalidateAllL1Tlbs.mask() | g6::kVmL2Cntl2_InvalidateL2Cache.mask();
// Step 4.
constexpr uint32_t kL2Cntl3Value = g6::kVmL2Cntl3_L2CacheBigkAssociativity.mask() | (uint32_t{kVmFragmentLimit} << g6::kVmL2Cntl3_BankSelectShift) |
                                   (uint32_t{kVmFragmentLimit} << g6::kVmL2Cntl3_L2CacheBigkFragmentSizeShift);
// Step 5.
constexpr uint32_t kContext0Cntl = g6::kVmContext0Cntl_EnableContext.mask() | g6::kVmContext0Cntl_PageTableDepth.place(0) |
                                   g6::kVmContext0Cntl_RangeProtectionFaultEnableDefault.mask();
// Step 8: the interrupt and default enables of the six fault classes (VM_CONTEXT1_CNTL has the field layout of VM_CONTEXT0_CNTL).
constexpr uint32_t kFaultEnables =
    g6::kVmContext0Cntl_RangeProtectionFaultEnableInterrupt.mask() | g6::kVmContext0Cntl_RangeProtectionFaultEnableDefault.mask() |
    g6::kVmContext0Cntl_DummyPageProtectionFaultEnableInterrupt.mask() | g6::kVmContext0Cntl_DummyPageProtectionFaultEnableDefault.mask() |
    g6::kVmContext0Cntl_Pde0ProtectionFaultEnableInterrupt.mask() | g6::kVmContext0Cntl_Pde0ProtectionFaultEnableDefault.mask() |
    g6::kVmContext0Cntl_ValidProtectionFaultEnableInterrupt.mask() | g6::kVmContext0Cntl_ValidProtectionFaultEnableDefault.mask() |
    g6::kVmContext0Cntl_ReadProtectionFaultEnableInterrupt.mask() | g6::kVmContext0Cntl_ReadProtectionFaultEnableDefault.mask() |
    g6::kVmContext0Cntl_WriteProtectionFaultEnableInterrupt.mask() | g6::kVmContext0Cntl_WriteProtectionFaultEnableDefault.mask();
// Step 6: three registers the drivers clear without naming them.
constexpr uint32_t kUnnamedClears[] = {0x15D4, 0x15D8, 0x15DC};
// 5.6: the two SDMA engines, 0x800 apart.
constexpr uint32_t kSdmaEngineOffsets[] = {0, 0x800};

constexpr bool page_aligned(uint64_t address) { return (address & (kPageBytes - 1)) == 0; }
constexpr uint32_t page_number(uint64_t address) { return static_cast<uint32_t>(address >> 12); }

}  // namespace

uint32_t fragment_for(uint64_t va, uint64_t pa, uint64_t bytes, uint32_t limit) {
  const uint64_t pages = bytes / kPageBytes;
  if (pages < 2 || !page_aligned(va) || !page_aligned(pa)) return 0;
  // Alignment of both addresses in pages: the lowest set bit of (va | pa) >> 12 (all of them aligned when both are 0).
  const uint64_t both = (va | pa) >> 12;
  const uint32_t aligned = both == 0 ? 63u : static_cast<uint32_t>(__builtin_ctzll(both));
  const uint32_t fits = 63u - static_cast<uint32_t>(__builtin_clzll(pages));   // floor(log2(pages)), pages >= 2
  uint32_t f = aligned < fits ? aligned : fits;
  f = f < limit ? f : limit;
  return f > kPteFragmentMax ? kPteFragmentMax : f;
}

bool vm_space_layout(uint32_t size_gib, VmSpaceLayout* out) {
  if (size_gib == 0 || size_gib > 1024 || (size_gib & (size_gib - 1)) != 0) [[unlikely]] return false;
  const uint32_t bits = static_cast<uint32_t>(__builtin_ctz(size_gib)) + 18;   // page-number bits translated
  VmSpaceLayout layout;
  layout.size_gib = size_gib;
  layout.pages = uint64_t{size_gib} << 18;
  layout.block_size = size_gib <= 8 ? bits - 9 : (bits + 3) / 2;
  layout.directory_entries = static_cast<uint32_t>(layout.pages >> layout.block_size);
  layout.table_entries = 1u << layout.block_size;
  *out = layout;
  return true;
}

uint64_t default_gart_bytes(Chip chip) {
  return chip == Chip::Hainan ? uint64_t{256} << 20 : uint64_t{1} << 30;
}

bool place_gart(const FbRange& vram, uint64_t gart_bytes, uint64_t* start) {
  constexpr uint64_t kAlign = uint64_t{2} << 20;
  if (gart_bytes == 0 || gart_bytes >= kMcAddressLimit || vram.end < vram.start || vram.end >= kMcAddressLimit) [[unlikely]] return false;
  // The hole above video memory starts at its first aligned address; the hole below ends at video memory's start, aligned down.
  const uint64_t above = (vram.end + kAlign) & ~(kAlign - 1);
  const uint64_t above_bytes = above < kMcAddressLimit ? kMcAddressLimit - above : 0;
  const uint64_t below_bytes = vram.start;
  if (above_bytes >= below_bytes) {
    if (above_bytes < gart_bytes) [[unlikely]] return false;
    *start = above;
    return true;
  }
  if (below_bytes < gart_bytes) [[unlikely]] return false;
  *start = (vram.start - gart_bytes) & ~(kAlign - 1);
  return true;
}

VmFault decode_vm_fault(Chip chip, uint32_t status, uint32_t page, uint32_t mcclient) {
  VmFault fault;
  fault.status = status;
  fault.page = page;
  fault.address = uint64_t{page} << 12;
  fault.protections = g6::kVmContext1ProtectionFaultStatus_Protections.take(status);
  fault.client_id = chip == Chip::Hawaii ? g7::kVmContext1ProtectionFaultStatus_HawaiiMemoryClientId.take(status)
                                         : g6::kVmContext1ProtectionFaultStatus_MemoryClientId.take(status);
  fault.write = g6::kVmContext1ProtectionFaultStatus_MemoryClientRwMask.take(status) != 0;
  fault.vmid = g6::kVmContext1ProtectionFaultStatus_FaultVmid.take(status);
  if (chip_info(chip).generation == Generation::Gfx7) {
    for (uint32_t i = 0; i < 4; ++i) {
      const char c = static_cast<char>(mcclient >> (24 - 8 * i));
      fault.client[i] = (c >= 0x20 && c < 0x7F) ? c : '?';   // the register is four ASCII characters; anything else is shown as '?'
    }
    fault.client[4] = 0;
  }
  return fault;
}

uint32_t AmdSiVm::page_table_base_register(uint32_t vmid) {
  if (vmid > 15) [[unlikely]] return 0;
  return vmid < 8 ? g6::kVmContext0PageTableBaseAddr + 4 * vmid : g6::kVmContext8PageTableBaseAddr + 4 * (vmid - 8);
}

bool AmdSiVm::set_page_table(uint32_t vmid, uint64_t mc_address) {
  if (vmid > 15 || !page_aligned(mc_address) || mc_address >= kMcAddressLimit) [[unlikely]] return false;
  access_.write(page_table_base_register(vmid), page_number(mc_address));
  return true;
}

bool AmdSiVm::enable(const VmConfig& config) {
  const uint64_t gart_end = config.gart_start + config.gart_bytes - 1;
  if (config.gart_bytes == 0 || !page_aligned(config.gart_start) || !page_aligned(config.gart_bytes) || config.gart_start >= kMcAddressLimit ||
      config.gart_bytes > kMcAddressLimit - config.gart_start) [[unlikely]] {
    return false;
  }
  if (!page_aligned(config.gart_table) || config.gart_table >= kMcAddressLimit || !page_aligned(config.dummy_page) ||
      config.dummy_page >= kMcAddressLimit) [[unlikely]] {
    return false;
  }
  if (config.space.block_size < 9 || config.space.pages == 0 || config.space.pages > (uint64_t{1} << 32)) [[unlikely]] return false;
  const Generation generation = chip_info(chip_).generation;

  access_.write(g6::kMcVmMxL1TlbCntl, kL1TlbValue);                     // 1
  access_.write(g6::kVmL2Cntl, kL2Value);                               // 2
  access_.write(g6::kVmL2Cntl2, kL2Cntl2Value);                         // 3
  access_.write(g6::kVmL2Cntl3, kL2Cntl3Value);                         // 4
  access_.write(g6::kVmContext0PageTableStartAddr, page_number(config.gart_start));   // 5
  access_.write(g6::kVmContext0PageTableEndAddr, page_number(gart_end));
  access_.write(g6::kVmContext0PageTableBaseAddr, page_number(config.gart_table));
  access_.write(g6::kVmContext0ProtectionFaultDefaultAddr, page_number(config.dummy_page));
  access_.write(g6::kVmContext0Cntl2, 0);
  access_.write(g6::kVmContext0Cntl, kContext0Cntl);
  for (const uint32_t offset : kUnnamedClears) access_.write(offset, 0);   // 6
  access_.write(g6::kVmContext1PageTableStartAddr, 0);                 // 7
  access_.write(g6::kVmContext1PageTableEndAddr, static_cast<uint32_t>(config.space.pages - 1));
  for (uint32_t vmid = 1; vmid < 16; ++vmid) access_.write(page_table_base_register(vmid), page_number(config.gart_table));
  access_.write(g6::kVmContext1ProtectionFaultDefaultAddr, page_number(config.dummy_page));   // 8
  access_.write(g6::kVmContext1Cntl2, 4);
  access_.write(g6::kVmContext1Cntl, g6::kVmContext0Cntl_EnableContext.mask() | g6::kVmContext0Cntl_PageTableDepth.place(1) |
                                         g6::kVmContext0Cntl_PageTableBlockSize.place(config.space.block_size - 9) | kFaultEnables);
  if (generation == Generation::Gfx7) {                                 // 9
    if (chip_ == Chip::Kaveri) (void)access_.update(g7::kChubControl, g7::kChubControl_BypassVm.mask(), 0);
    for (uint32_t vmid = 0; vmid < 16; ++vmid) {
      AmdSiRegisterAccess::SrbmSelection select(access_, 0, 0, 0, vmid);
      access_.write(g7::kShMemConfig, 0);       // radeon's default
      access_.write(g7::kShMemApe1Base, 1);     // an empty second aperture
      access_.write(g7::kShMemApe1Limit, 0);
      access_.write(g7::kShMemBases, 0);
      for (const uint32_t engine : kSdmaEngineOffsets) {
        access_.write(g7::kSdma0GfxVirtualAddr + engine, 0);
        access_.write(g7::kSdma0GfxApe1Cntl + engine, 0);
      }
    }
  }
  flush_tlb(1u << 0);                                                   // 10
  enabled_ = true;
  return true;
}

void AmdSiVm::disable() {
  access_.write(g6::kVmContext0Cntl, 0);
  access_.write(g6::kVmContext1Cntl, 0);
  (void)access_.update(g6::kMcVmMxL1TlbCntl, g6::kMcVmMxL1TlbCntl_EnableL1Tlb.mask() | g6::kMcVmMxL1TlbCntl_EnableL1FragmentProcessing.mask(), 0);
  (void)access_.update(g6::kVmL2Cntl, g6::kVmL2Cntl_EnableL2Cache.mask(), 0);
  enabled_ = false;
}

void AmdSiVm::flush_tlb(uint32_t context_mask) {
  access_.write(g6::kHdpMemCoherencyFlushCntl, 1);
  access_.write(g6::kVmInvalidateRequest, context_mask & 0xFFFFu);
  (void)access_.read(g6::kVmInvalidateResponse);
}

bool AmdSiVm::read_fault(VmFault* fault) {
  const uint32_t status = access_.read(g6::kVmContext1ProtectionFaultStatus);
  const uint32_t page = access_.read(g6::kVmContext1ProtectionFaultAddr);
  if (status == 0 && page == 0) return false;
  const uint32_t client = chip_info(chip_).generation == Generation::Gfx7 ? access_.read(g7::kVmContext1ProtectionFaultMcclient) : 0;
  *fault = decode_vm_fault(chip_, status, page, client);
  return true;
}

void AmdSiVm::acknowledge_fault() {
  (void)access_.update(g6::kVmContext1Cntl2, 1u << 0, 1u << 0);
}

}  // namespace hardware::amd_si
