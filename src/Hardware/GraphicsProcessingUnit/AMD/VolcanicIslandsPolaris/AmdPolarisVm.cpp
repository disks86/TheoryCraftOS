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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint64_t kFourGib = uint64_t{1} << 32;
constexpr uint64_t kGib = uint64_t{1} << 30;

constexpr bool page_aligned(uint64_t value) { return (value & (kGpuPageBytes - 1)) == 0; }

uint64_t next_power_of_two(uint64_t value) {
  if (value <= 1) return 1;
  return uint64_t{1} << (64 - __builtin_clzll(value - 1));
}

uint32_t log2_exact(uint64_t value) { return static_cast<uint32_t>(__builtin_ctzll(value)); }

// The *_PROTECTION_FAULT_ENABLE_DEFAULT bits of 9.2 step 8 (context 1); Topaz (7.8 step 4) has no execute bit there.
constexpr uint32_t kContext1DefaultsTopaz =
    reg::kVmContext1Cntl_RangeProtectionFaultEnableDefault.mask() | reg::kVmContext1Cntl_DummyPageProtectionFaultEnableDefault.mask() |
    reg::kVmContext1Cntl_Pde0ProtectionFaultEnableDefault.mask() | reg::kVmContext1Cntl_ValidProtectionFaultEnableDefault.mask() |
    reg::kVmContext1Cntl_ReadProtectionFaultEnableDefault.mask() | reg::kVmContext1Cntl_WriteProtectionFaultEnableDefault.mask();
constexpr uint32_t kContext1Defaults = kContext1DefaultsTopaz | reg::kVmContext1Cntl_ExecuteProtectionFaultEnableDefault.mask();

// The seven *_ENABLE_INTERRUPT bits (identical positions in VM_CONTEXT0_CNTL and VM_CONTEXT1_CNTL).
constexpr uint32_t kFaultInterrupts =
    reg::kVmContext1Cntl_RangeProtectionFaultEnableInterrupt.mask() | reg::kVmContext1Cntl_DummyPageProtectionFaultEnableInterrupt.mask() |
    reg::kVmContext1Cntl_Pde0ProtectionFaultEnableInterrupt.mask() | reg::kVmContext1Cntl_ValidProtectionFaultEnableInterrupt.mask() |
    reg::kVmContext1Cntl_ReadProtectionFaultEnableInterrupt.mask() | reg::kVmContext1Cntl_WriteProtectionFaultEnableInterrupt.mask() |
    reg::kVmContext1Cntl_ExecuteProtectionFaultEnableInterrupt.mask();
static_assert(reg::kVmContext0Cntl_RangeProtectionFaultEnableInterrupt.shift == reg::kVmContext1Cntl_RangeProtectionFaultEnableInterrupt.shift);
static_assert(reg::kVmContext0Cntl_ExecuteProtectionFaultEnableInterrupt.shift == reg::kVmContext1Cntl_ExecuteProtectionFaultEnableInterrupt.shift);

constexpr uint32_t kL2Cntl4Taps =
    reg::kVmL2Cntl4_VmcTapContext0PdeRequestPhysical.mask() | reg::kVmL2Cntl4_VmcTapContext0PdeRequestShared.mask() |
    reg::kVmL2Cntl4_VmcTapContext0PdeRequestSnoop.mask() | reg::kVmL2Cntl4_VmcTapContext0PteRequestPhysical.mask() |
    reg::kVmL2Cntl4_VmcTapContext0PteRequestShared.mask() | reg::kVmL2Cntl4_VmcTapContext0PteRequestSnoop.mask() |
    reg::kVmL2Cntl4_VmcTapContext1PdeRequestPhysical.mask() | reg::kVmL2Cntl4_VmcTapContext1PdeRequestShared.mask() |
    reg::kVmL2Cntl4_VmcTapContext1PdeRequestSnoop.mask() | reg::kVmL2Cntl4_VmcTapContext1PteRequestPhysical.mask() |
    reg::kVmL2Cntl4_VmcTapContext1PteRequestShared.mask() | reg::kVmL2Cntl4_VmcTapContext1PteRequestSnoop.mask();

constexpr uint32_t kPrtFields = reg::kVmPrtCntl_CbDisableReadFaultOnUnmappedAccess.mask() |
                                reg::kVmPrtCntl_CbDisableWriteFaultOnUnmappedAccess.mask() |
                                reg::kVmPrtCntl_TcDisableReadFaultOnUnmappedAccess.mask() |
                                reg::kVmPrtCntl_TcDisableWriteFaultOnUnmappedAccess.mask() | reg::kVmPrtCntl_L2CacheStoreInvalidEntries.mask() |
                                reg::kVmPrtCntl_L1TlbStoreInvalidEntries.mask() | reg::kVmPrtCntl_MaskPde0Fault.mask();

constexpr uint32_t kL1TlbFields = reg::kMcVmMxL1TlbCntl_EnableL1Tlb.mask() | reg::kMcVmMxL1TlbCntl_EnableL1FragmentProcessing.mask() |
                                  reg::kMcVmMxL1TlbCntl_EnableAdvancedDriverModel.mask();

constexpr uint64_t kGartFlags = pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable;

// Whether [address, + bytes) touches the reserved holes at the bottom and top of a VM (or wraps).
bool reserved_range(const VmLayout& layout, uint64_t address, uint64_t bytes) {
  const uint64_t top = layout.bytes() - layout.reserved_top;
  return address < layout.reserved_bottom || address > top || bytes > top - address;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- entries

bool pte_encode(uint64_t address, uint64_t flags, uint32_t fragment, uint64_t* out) {
  if ((address & ~pte::kFrameMask) != 0 || (flags & ~pte::kFlagMask) != 0 || fragment > 31) [[unlikely]] return false;
  *out = address | flags | (uint64_t{fragment} << pte::kFragmentShift) | pte::kValid;
  return true;
}

bool pde_encode(uint64_t table_address, bool system, uint64_t* out) {
  if ((table_address & ~pte::kFrameMask) != 0) [[unlikely]] return false;
  *out = table_address | pte::kValid | (system ? (pte::kSystem | pte::kSnooped) : 0);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- sizes

bool place_gart(uint64_t vram_start, uint64_t vram_end, uint64_t bytes, GartPlacement* out) {
  if (bytes == 0 || !page_aligned(bytes) || bytes > kMcAddressLimit || vram_end < vram_start || vram_end >= kMcAddressLimit) [[unlikely]] {
    return false;
  }
  const uint64_t below = vram_start;
  const uint64_t above_start = (vram_end + 1 + kFourGib - 1) & ~(kFourGib - 1);
  const uint64_t above = above_start >= kMcAddressLimit ? 0 : kMcAddressLimit - above_start;
  if (bytes > below && bytes > above) [[unlikely]] return false;
  GartPlacement placement;
  placement.bytes = bytes;
  placement.start = ((below >= bytes && below < above) || above < bytes) ? 0 : kMcAddressLimit - bytes;
  *out = placement;
  return true;
}

VmLayout vm_layout(uint64_t ram_bytes) {
  const uint64_t ram_gib = ram_bytes / kGib + ((ram_bytes % kGib) != 0);
  uint64_t gib = ram_gib > (1024 / 3) ? 1024 : 3 * ram_gib;
  gib = gib < 64 ? 64 : gib;
  gib = next_power_of_two(gib);
  gib = gib > 1024 ? 1024 : gib;
  VmLayout layout;
  layout.gib = gib;
  layout.pages = gib << 18;
  layout.directory_entries = layout.pages >> layout.block_bits;
  return layout;
}

// ------------------------------------------------------------------------------------------------------------------- 9.2, 7.6

uint32_t page_table_base_register(uint32_t vmid) {
  return vmid < 8 ? reg::kVmContext0PageTableBaseAddr + vmid : reg::kVmContext8PageTableBaseAddr + (vmid - 8);
}

bool gart_enable(AmdPolarisAccess& access, const GartEnableConfig& config) {
  if (!page_aligned(config.table_mc) || !page_aligned(config.dummy_page) || config.gart.bytes == 0 || !page_aligned(config.gart.start) ||
      config.vm.pages == 0 || config.vm.block_bits < 9) [[unlikely]] {
    return false;
  }
  const bool topaz = access.info().chip == Chip::Topaz;
  const uint32_t fragment = config.vm.fragment;
  // 1.
  access.update(reg::kMcVmMxL1TlbCntl,
                kL1TlbFields | reg::kMcVmMxL1TlbCntl_SystemAccessMode.mask() | reg::kMcVmMxL1TlbCntl_SystemApertureUnmappedAccess.mask(),
                kL1TlbFields | reg::kMcVmMxL1TlbCntl_SystemAccessMode.place(3));
  // 2.
  const uint32_t l2_mask = reg::kVmL2Cntl_EnableL2Cache.mask() | reg::kVmL2Cntl_EnableL2FragmentProcessing.mask() |
                           reg::kVmL2Cntl_EnableL2PteCacheLruUpdateByWrite.mask() | reg::kVmL2Cntl_EnableL2Pde0CacheLruUpdateByWrite.mask() |
                           reg::kVmL2Cntl_EffectiveL2QueueSize.mask() | reg::kVmL2Cntl_Context1IdentityAccessMode.mask() |
                           reg::kVmL2Cntl_EnableDefaultPageOutToSystemMemory.mask();
  const uint32_t l2_value = reg::kVmL2Cntl_EnableL2Cache.mask() | reg::kVmL2Cntl_EnableL2FragmentProcessing.mask() |
                            reg::kVmL2Cntl_EnableL2PteCacheLruUpdateByWrite.mask() | reg::kVmL2Cntl_EnableL2Pde0CacheLruUpdateByWrite.mask() |
                            reg::kVmL2Cntl_EffectiveL2QueueSize.place(7) | reg::kVmL2Cntl_Context1IdentityAccessMode.place(1) |
                            reg::kVmL2Cntl_EnableDefaultPageOutToSystemMemory.mask();
  access.update(reg::kVmL2Cntl, l2_mask, l2_value);
  // 3 (7.8 step 4 writes the two bits as the whole register).
  const uint32_t invalidate = reg::kVmL2Cntl2_InvalidateAllL1Tlbs.mask() | reg::kVmL2Cntl2_InvalidateL2Cache.mask();
  if (topaz) {
    access.write(reg::kVmL2Cntl2, invalidate);
  } else {
    access.update(reg::kVmL2Cntl2, invalidate, invalidate);
  }
  // 4.
  access.update(reg::kVmL2Cntl3,
                reg::kVmL2Cntl3_L2CacheBigkAssociativity.mask() | reg::kVmL2Cntl3_BankSelect.mask() | reg::kVmL2Cntl3_L2CacheBigkFragmentSize.mask(),
                reg::kVmL2Cntl3_L2CacheBigkAssociativity.place(1) | reg::kVmL2Cntl3_BankSelect.place(fragment) |
                    reg::kVmL2Cntl3_L2CacheBigkFragmentSize.place(fragment));
  // 5 (not on Topaz: 7.8 step 4 has no VM_L2_CNTL4 write).
  if (!topaz) access.update(reg::kVmL2Cntl4, kL2Cntl4Taps, 0);
  // 6: context 0, the GART.
  access.write(reg::kVmContext0PageTableStartAddr, static_cast<uint32_t>(config.gart.start >> kGpuPageShift));
  access.write(reg::kVmContext0PageTableEndAddr, static_cast<uint32_t>(config.gart.end() >> kGpuPageShift));
  access.write(reg::kVmContext0PageTableBaseAddr, static_cast<uint32_t>(config.table_mc >> kGpuPageShift));
  access.write(reg::kVmContext0ProtectionFaultDefaultAddr, static_cast<uint32_t>(config.dummy_page >> kGpuPageShift));
  access.write(reg::kVmContext0Cntl2, 0);
  access.update(reg::kVmContext0Cntl,
                reg::kVmContext0Cntl_EnableContext.mask() | reg::kVmContext0Cntl_PageTableDepth.mask() |
                    reg::kVmContext0Cntl_RangeProtectionFaultEnableDefault.mask(),
                reg::kVmContext0Cntl_EnableContext.mask() | reg::kVmContext0Cntl_RangeProtectionFaultEnableDefault.mask());
  // 7.
  access.write(reg::kVmL2Context1IdentityApertureLowAddr, 0);
  access.write(reg::kVmL2Context1IdentityApertureHighAddr, 0);
  access.write(reg::kVmL2ContextIdentityPhysicalOffset, 0);
  // 8: contexts 1 to 15.
  access.write(reg::kVmContext1PageTableStartAddr, 0);
  access.write(reg::kVmContext1PageTableEndAddr, static_cast<uint32_t>(config.vm.pages - 1));
  for (uint32_t vmid = 1; vmid < 16; ++vmid) access.write(page_table_base_register(vmid), static_cast<uint32_t>(config.table_mc >> kGpuPageShift));
  access.write(reg::kVmContext1ProtectionFaultDefaultAddr, static_cast<uint32_t>(config.dummy_page >> kGpuPageShift));
  access.write(reg::kVmContext1Cntl2, 4);
  const uint32_t defaults = topaz ? kContext1DefaultsTopaz : kContext1Defaults;
  access.update(reg::kVmContext1Cntl,
                reg::kVmContext1Cntl_EnableContext.mask() | reg::kVmContext1Cntl_PageTableDepth.mask() | kContext1Defaults |
                    reg::kVmContext1Cntl_PageTableBlockSize.mask(),
                reg::kVmContext1Cntl_EnableContext.mask() | reg::kVmContext1Cntl_PageTableDepth.place(1) | defaults |
                    reg::kVmContext1Cntl_PageTableBlockSize.place(config.vm.block_bits - 9));
  // 9.
  flush_vmids(access, 1);
  return true;
}

void set_vm_fault_interrupts(AmdPolarisAccess& access, bool enable) {
  const uint32_t value = enable ? kFaultInterrupts : 0;
  access.update(reg::kVmContext0Cntl, kFaultInterrupts, value);
  access.update(reg::kVmContext1Cntl, kFaultInterrupts, value);
}

void gart_disable(AmdPolarisAccess& access) {
  set_vm_fault_interrupts(access, false);
  access.write(reg::kVmContext0Cntl, 0);
  access.write(reg::kVmContext1Cntl, 0);
  access.update(reg::kMcVmMxL1TlbCntl, kL1TlbFields, 0);
  access.update(reg::kVmL2Cntl, reg::kVmL2Cntl_EnableL2Cache.mask(), 0);
  access.write(reg::kVmL2Cntl2, 0);
}

// ------------------------------------------------------------------------------------------------------------------- 9.4

void hdp_flush(AmdPolarisAccess& access) {
  access.write(reg::kHdpMemCoherencyFlushCntl, 1);
  (void)access.read(reg::kHdpMemCoherencyFlushCntl);
}

void hdp_invalidate(AmdPolarisAccess& access) {
  access.write(reg::kHdpDebug0, 1);
  (void)access.read(reg::kHdpDebug0);
}

void flush_vmids(AmdPolarisAccess& access, uint16_t mask) { access.write(reg::kVmInvalidateRequest, mask); }

uint16_t flush_pasid(AmdPolarisAccess& access, uint16_t pasid) {
  uint16_t mask = 0;
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    const uint32_t mapping = access.read(reg::kAtcVmid0PasidMapping + vmid);
    // Both tests are plain loads already done: combined without a branch.
    const uint32_t hit = uint32_t{reg::kAtcVmid0PasidMapping_Valid.take(mapping) != 0} &
                         uint32_t{reg::kAtcVmid0PasidMapping_Pasid.take(mapping) == pasid};
    mask = static_cast<uint16_t>(mask | (hit << vmid));
  }
  if (mask != 0) {
    flush_vmids(access, mask);
    (void)access.read(reg::kVmInvalidateResponse);
  }
  return mask;
}

void set_vmid_pasid(AmdPolarisAccess& access, uint32_t vmid, uint16_t pasid) { access.write(reg::kIhVmid0Lut + (vmid & 0xF), pasid); }

// ------------------------------------------------------------------------------------------------------------------- 9.5

void set_prt(AmdPolarisAccess& access, bool enable, const VmLayout& layout) {
  access.update(reg::kVmPrtCntl, kPrtFields, enable ? kPrtFields : 0);
  const uint32_t low = enable ? static_cast<uint32_t>(layout.reserved_bottom >> kGpuPageShift) : 0x0FFFFFFF;
  const uint32_t high = enable ? static_cast<uint32_t>(layout.pages - (layout.reserved_top >> kGpuPageShift)) : 0;
  for (uint32_t i = 0; i < 4; ++i) {
    access.write(reg::kVmPrtAperture0LowAddr + i, low);
    access.write(reg::kVmPrtAperture0HighAddr + i, high);
  }
}

// ------------------------------------------------------------------------------------------------------------------- 9.6

VmFault decode_vm_fault(uint32_t source, uint32_t fault_page, uint32_t status, uint32_t mcclient) {
  VmFault fault;
  fault.source = source;
  fault.address = uint64_t{reg::kVmContext1ProtectionFaultAddr_LogicalPageAddr.take(fault_page)} << kGpuPageShift;
  fault.status = status;
  fault.protections = reg::kVmContext1ProtectionFaultStatus_Protections.take(status);
  fault.client_id = reg::kVmContext1ProtectionFaultStatus_MemoryClientId.take(status);
  fault.vmid = reg::kVmContext1ProtectionFaultStatus_Vmid.take(status);
  fault.write = reg::kVmContext1ProtectionFaultStatus_MemoryClientRw.take(status) != 0;
  fault.atomic = reg::kVmContext1ProtectionFaultStatus_Atomic.take(status) != 0;
  fault.mcclient = mcclient;
  for (uint32_t i = 0; i < 4; ++i) fault.client[i] = static_cast<char>((mcclient >> (24 - 8 * i)) & 0xFF);
  fault.client[4] = 0;
  return fault;
}

VmFault read_and_ack_vm_fault(AmdPolarisAccess& access, uint32_t source) {
  const uint32_t page = access.read(reg::kVmContext1ProtectionFaultAddr);
  const uint32_t status = access.read(reg::kVmContext1ProtectionFaultStatus);
  const uint32_t client = access.read(reg::kVmContext1ProtectionFaultMcclient);
  access.update(reg::kVmContext1Cntl2, 1, 1);
  return decode_vm_fault(source, page, status, client);
}

// ------------------------------------------------------------------------------------------------------------------- the GART

const char* vm_result_name(VmResult result) {
  switch (result) {
    case VmResult::Done: return "done";
    case VmResult::OutOfMemory: return "out of memory";
    case VmResult::BadRange: return "bad range";
    case VmResult::AlreadyMapped: return "already mapped";
    case VmResult::NotReady: return "not ready";
    case VmResult::NoSpace: return "no GART space";
  }
  return "?";
}

AmdPolarisGart::AmdPolarisGart(AmdPolarisAccess& access, driver::IRegisterSpace& table, uint64_t table_mc, const GartPlacement& placement,
                               uint64_t dummy_page)
    : access_(access), table_(table), table_mc_(table_mc), placement_(placement), dummy_page_(dummy_page) {}

bool AmdPolarisGart::initialize() {
  kernel::ScopedMutex guard(mutex_);
  const uint64_t pages = placement_.pages();
  if (pages == 0 || !page_aligned(placement_.start) || !page_aligned(placement_.bytes) || table_.length() / 8 < pages ||
      placement_.start > kMcAddressLimit - placement_.bytes) [[unlikely]] {
    return false;
  }
  if (!pte_encode(dummy_page_, kGartFlags | pte::kExecutable, 0, &dummy_entry_)) [[unlikely]] return false;
  if (!space_.reset(placement_.start, placement_.bytes)) [[unlikely]] return false;
  for (uint64_t page = 0; page < pages; ++page) write_entry_locked(page, dummy_entry_);
  flush_locked();
  ready_ = true;
  return true;
}

bool AmdPolarisGart::in_window(uint64_t gart_address, uint64_t bytes) const {
  return bytes != 0 && page_aligned(gart_address) && page_aligned(bytes) && gart_address >= placement_.start &&
         gart_address - placement_.start <= placement_.bytes && bytes <= placement_.bytes - (gart_address - placement_.start);
}

void AmdPolarisGart::flush_locked() {
  hdp_flush(access_);
  flush_vmids(access_, 1);
}

Optional<uint64_t> AmdPolarisGart::allocate(uint64_t bytes, uint64_t alignment) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_ || bytes == 0 || bytes > UINT64_MAX - (kGpuPageBytes - 1)) [[unlikely]] return {};
  const uint64_t rounded = (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1);
  return space_.allocate(rounded, alignment < kGpuPageBytes ? kGpuPageBytes : alignment);
}

bool AmdPolarisGart::release(uint64_t gart_address) {
  kernel::ScopedMutex guard(mutex_);
  return ready_ && space_.release(gart_address);
}

VmResult AmdPolarisGart::map(uint64_t gart_address, uint64_t physical, uint64_t bytes, uint64_t flags) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return VmResult::NotReady;
  if (!in_window(gart_address, bytes) || !page_aligned(physical) || physical > kMcAddressLimit - bytes || (flags & ~kGartFlags) != 0) [[unlikely]] {
    return VmResult::BadRange;
  }
  const uint64_t first = (gart_address - placement_.start) / kGpuPageBytes;
  const uint64_t count = bytes / kGpuPageBytes;
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t entry = 0;
    if (!pte_encode(physical + i * kGpuPageBytes, flags | pte::kExecutable, 0, &entry)) [[unlikely]] return VmResult::BadRange;
    write_entry_locked(first + i, entry);
  }
  flush_locked();
  return VmResult::Done;
}

VmResult AmdPolarisGart::unmap(uint64_t gart_address, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return VmResult::NotReady;
  if (!in_window(gart_address, bytes)) [[unlikely]] return VmResult::BadRange;
  const uint64_t first = (gart_address - placement_.start) / kGpuPageBytes;
  for (uint64_t i = 0; i < bytes / kGpuPageBytes; ++i) write_entry_locked(first + i, dummy_entry_);
  flush_locked();
  return VmResult::Done;
}

uint64_t AmdPolarisGart::entry(uint64_t gart_address) {
  kernel::ScopedMutex guard(mutex_);
  if (!in_window(gart_address & ~(kGpuPageBytes - 1), kGpuPageBytes)) return 0;
  return table_.read64(((gart_address - placement_.start) / kGpuPageBytes) * 8);
}

Optional<uint64_t> AmdPolarisGart::translate(uint64_t gart_address) {
  const uint64_t value = entry(gart_address);
  if ((value & pte::kValid) == 0 || value == dummy_entry_) return {};
  return pte_address(value) | (gart_address & (kGpuPageBytes - 1));
}

// ------------------------------------------------------------------------------------------------------------------- per-process VMs

uint64_t AmdPolarisVmFormat::table_entry(uint64_t table_bus_address, uint32_t) const {
  return (table_bus_address & pte::kFrameMask) | pte::kValid | pte::kSystem | pte::kSnooped;
}

uint64_t AmdPolarisVmFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const {
  if ((flags & pte::kPrt) != 0 && (flags & pte::kValid) == 0) return pte::kPrt;   // sparse: no page behind it
  return (physical & pte::kFrameMask) | (flags & (pte::kFlagMask | pte::kFragmentMask)) | pte::kValid;
}

bool AmdPolarisVmFormat::present(uint64_t entry, uint32_t) const { return (entry & (pte::kValid | pte::kPrt)) != 0; }
bool AmdPolarisVmFormat::is_block(uint64_t, uint32_t) const { return false; }
uint64_t AmdPolarisVmFormat::table_address(uint64_t entry, uint32_t) const { return entry & pte::kFrameMask; }
uint64_t AmdPolarisVmFormat::leaf_address(uint64_t entry, uint32_t) const { return entry & pte::kFrameMask; }
void AmdPolarisVmFormat::entries_written(ConstByteView entries, bool) const { driver::dma_clean(entries); }

uint64_t vm_mapping_flags(const VmMapping& mapping) {
  uint64_t flags = 0;
  flags |= mapping.system ? pte::kSystem : 0;
  flags |= (mapping.system & mapping.snooped) ? pte::kSnooped : 0;
  flags |= mapping.readable ? pte::kReadable : 0;
  flags |= mapping.writeable ? pte::kWriteable : 0;
  flags |= mapping.executable ? pte::kExecutable : 0;
  return flags;
}

AmdPolarisVmSpace::AmdPolarisVmSpace(allocators::IAllocator& allocator, AmdPolarisGart& gart, const VmLayout& layout)
    : gart_(gart), layout_(layout), builder_(allocator, format_) {}

VmResult AmdPolarisVmSpace::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (builder_.ready()) [[unlikely]] return VmResult::NotReady;
  const uint64_t entries = layout_.directory_entries;
  const uint64_t reserved = layout_.reserved_bottom + layout_.reserved_top;
  if (entries < 2 || (entries & (entries - 1)) != 0 || layout_.block_bits != 10 || layout_.bytes() <= reserved ||
      !page_aligned(layout_.reserved_bottom) || !page_aligned(layout_.reserved_top)) [[unlikely]] {
    return VmResult::BadRange;
  }
  driver::PageTableShape shape;
  shape.levels = 2;
  shape.index_bits[0] = static_cast<uint8_t>(log2_exact(entries));
  shape.index_bits[1] = static_cast<uint8_t>(layout_.block_bits);
  shape.page_shift = kGpuPageShift;
  shape.entry_bytes = 8;
  if (!builder_.initialize(shape, false)) [[unlikely]] return VmResult::OutOfMemory;
  directory_bytes_ = (shape.table_bytes(0) + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1);
  const Optional<uint64_t> slot = gart_.allocate(directory_bytes_);
  if (!slot.has_value()) [[unlikely]] {
    builder_.shutdown();
    return VmResult::NoSpace;
  }
  const VmResult mapped = gart_.map(slot.value(), builder_.root(), directory_bytes_, pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable);
  if (mapped != VmResult::Done) [[unlikely]] {
    (void)gart_.release(slot.value());
    builder_.shutdown();
    return mapped;
  }
  if (!space_.reset(layout_.reserved_bottom, layout_.bytes() - reserved)) [[unlikely]] {
    (void)gart_.unmap(slot.value(), directory_bytes_);
    (void)gart_.release(slot.value());
    builder_.shutdown();
    return VmResult::BadRange;
  }
  directory_mc_ = slot.value();
  return VmResult::Done;
}

void AmdPolarisVmSpace::shutdown() {
  detach();
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) return;
  (void)gart_.unmap(directory_mc_, directory_bytes_);
  (void)gart_.release(directory_mc_);
  directory_mc_ = 0;
  builder_.shutdown();
}

Optional<uint64_t> AmdPolarisVmSpace::allocate(uint64_t bytes, uint64_t alignment) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready() || bytes == 0 || bytes > UINT64_MAX - (kGpuPageBytes - 1)) [[unlikely]] return {};
  const uint64_t rounded = (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1);
  return space_.allocate(rounded, alignment < kGpuPageBytes ? kGpuPageBytes : alignment);
}

bool AmdPolarisVmSpace::release(uint64_t address) {
  kernel::ScopedMutex guard(mutex_);
  return builder_.ready() && space_.release(address);
}

VmResult AmdPolarisVmSpace::translate_result(driver::PageTableBuilder::Result result) const {
  switch (result) {
    case driver::PageTableBuilder::Result::Done: return VmResult::Done;
    case driver::PageTableBuilder::Result::OutOfMemory: return VmResult::OutOfMemory;
    case driver::PageTableBuilder::Result::BadRange: return VmResult::BadRange;
    case driver::PageTableBuilder::Result::AlreadyMapped: return VmResult::AlreadyMapped;
    case driver::PageTableBuilder::Result::NotReady: return VmResult::NotReady;
  }
  return VmResult::NotReady;
}

void AmdPolarisVmSpace::flush_locked() {
  if (access_) flush_vmids(*access_, static_cast<uint16_t>(1u << vmid_));
}

VmResult AmdPolarisVmSpace::map(uint64_t address, uint64_t physical, uint64_t bytes, const VmMapping& mapping) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmResult::NotReady;
  if (bytes == 0 || !page_aligned(physical) || physical > kMcAddressLimit - bytes || reserved_range(layout_, address, bytes)) [[unlikely]] {
    return VmResult::BadRange;
  }
  const VmResult result = translate_result(builder_.map(address, physical, bytes, vm_mapping_flags(mapping) | pte::kValid));
  if (result == VmResult::Done) flush_locked();
  return result;
}

VmResult AmdPolarisVmSpace::map_sparse(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return VmResult::NotReady;
  if (bytes == 0 || reserved_range(layout_, address, bytes)) [[unlikely]] return VmResult::BadRange;
  const VmResult result = translate_result(builder_.map(address, 0, bytes, pte::kPrt));
  if (result == VmResult::Done) flush_locked();
  return result;
}

bool AmdPolarisVmSpace::unmap(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return false;
  if (!builder_.unmap(address, bytes)) [[unlikely]] return false;
  flush_locked();
  return true;
}

Optional<uint64_t> AmdPolarisVmSpace::translate(uint64_t address) {
  kernel::ScopedMutex guard(mutex_);
  uint64_t entry = 0;
  uint32_t level = 0;
  if (!builder_.ready() || !builder_.entry_for(address, &entry, &level) || (entry & pte::kValid) == 0) return {};
  return pte_address(entry) | (address & (kGpuPageBytes - 1));
}

bool AmdPolarisVmSpace::entry_for(uint64_t address, uint64_t* entry) {
  kernel::ScopedMutex guard(mutex_);
  uint32_t level = 0;
  return builder_.ready() && builder_.entry_for(address, entry, &level);
}

bool AmdPolarisVmSpace::attach(AmdPolarisAccess& access, uint32_t vmid) {
  kernel::ScopedMutex guard(mutex_);
  if (vmid == 0 || vmid > 15 || !builder_.ready() || access_ != nullptr) [[unlikely]] return false;
  access.write(page_table_base_register(vmid), static_cast<uint32_t>(directory_mc_ >> kGpuPageShift));
  access_ = &access;
  vmid_ = vmid;
  flush_locked();
  return true;
}

void AmdPolarisVmSpace::detach() {
  kernel::ScopedMutex guard(mutex_);
  if (!access_) return;
  access_->write(page_table_base_register(vmid_), static_cast<uint32_t>(gart_.table_mc() >> kGpuPageShift));
  flush_locked();
  access_ = nullptr;
  vmid_ = 0;
}

Optional<uint32_t> AmdPolarisVmSpace::vmid() const {
  kernel::ScopedMutex guard(mutex_);
  if (!access_) return {};
  return vmid_;
}

// ------------------------------------------------------------------------------------------------------------------- VMIDs

Optional<uint32_t> AmdPolarisVmidPool::acquire() {
  constexpr uint32_t kAll = ((1u << (kLast + 1)) - 1) & ~((1u << kFirst) - 1);
  uint32_t taken = __atomic_load_n(&taken_, __ATOMIC_ACQUIRE);
  for (;;) {
    const uint32_t free = kAll & ~taken;
    if (free == 0) return {};
    const uint32_t vmid = static_cast<uint32_t>(__builtin_ctz(free));
    if (__atomic_compare_exchange_n(&taken_, &taken, taken | (1u << vmid), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return vmid;
  }
}

bool AmdPolarisVmidPool::release(uint32_t vmid) {
  if (vmid < kFirst || vmid > kLast) [[unlikely]] return false;
  const uint32_t bit = 1u << vmid;
  const uint32_t before = __atomic_fetch_and(&taken_, ~bit, __ATOMIC_ACQ_REL);
  return (before & bit) != 0;
}

}  // namespace hardware::amd_polaris
