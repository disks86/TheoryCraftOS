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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dMmu.hpp"

namespace hardware::vc6_v3d {

namespace {
constexpr uint64_t kPfnMask = reg::kPtePfn.mask();
constexpr uint64_t kFlagMask = reg::kPteSuperpage | reg::kPteBigpage | reg::kPteWriteable;
}  // namespace

// --- Vc6V3dPageFormat

uint64_t Vc6V3dPageFormat::table_entry(uint64_t table_bus_address, uint32_t) const { return (table_bus_address >> kPageShift) & kPfnMask; }
uint64_t Vc6V3dPageFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const {
  return reg::kPteValid | (flags & kFlagMask) | ((physical >> kPageShift) & kPfnMask);
}
bool Vc6V3dPageFormat::present(uint64_t entry, uint32_t) const { return (entry & reg::kPteValid) != 0; }
bool Vc6V3dPageFormat::is_block(uint64_t, uint32_t) const { return false; }
uint64_t Vc6V3dPageFormat::table_address(uint64_t entry, uint32_t) const { return (entry & kPfnMask) << kPageShift; }
uint64_t Vc6V3dPageFormat::leaf_address(uint64_t entry, uint32_t) const { return (entry & kPfnMask) << kPageShift; }
void Vc6V3dPageFormat::entries_written(ConstByteView entries, bool) const { driver::dma_clean(entries); }

driver::PageTableShape Vc6V3dPageFormat::shape() {
  driver::PageTableShape shape;
  shape.levels = 1;
  shape.index_bits[0] = 20;
  shape.page_shift = kPageShift;
  shape.entry_bytes = 4;
  return shape;
}

// --- names and clients

const char* mmu_status_name(MmuStatus status) {
  switch (status) {
    case MmuStatus::Ok: return "ok";
    case MmuStatus::CacheFlushTimeout: return "MMU cache flush timed out";
    case MmuStatus::TlbClearTimeout: return "TLB clear timed out";
    case MmuStatus::Dead: return "the hub does not answer";
  }
  return "?";
}

const char* axi_client_name(reg::AxiClient client) {
  switch (client) {
    case reg::AxiClient::L2t: return "L2T";
    case reg::AxiClient::Cle: return "CLE";
    case reg::AxiClient::Ptb: return "PTB";
    case reg::AxiClient::Pse: return "PSE";
    case reg::AxiClient::Csd: return "CSD";
    case reg::AxiClient::Tlb: return "TLB";
    case reg::AxiClient::Tfu: return "TFU";
    case reg::AxiClient::Mmu: return "MMU";
    case reg::AxiClient::Gmp: return "GMP";
    case reg::AxiClient::Unknown: return "unknown";
  }
  return "?";
}

reg::AxiClient axi_client(uint32_t axi_id, uint32_t version) {
  if (version >= 71) {
    const uint32_t id = axi_id & 0x7F;
    for (const reg::AxiRange& r : reg::kAxiClients71) {
      if (id >= r.first && id <= r.last) return r.client;
    }
    return reg::AxiClient::Unknown;
  }
  if (version >= 41) {
    const uint32_t id = axi_id & 0xFF;
    for (const reg::AxiRange& r : reg::kAxiClients4x) {
      if (id >= r.first && id <= r.last) return r.client;
    }
  }
  return reg::AxiClient::Unknown;
}

// --- Vc6V3dMmu

MmuWidths Vc6V3dMmu::read_widths() {
  const uint32_t info = hub_.read32(reg::kMmuDebugInfo);
  MmuWidths w;
  w.version = reg::kMmuDebugInfo_Version.take(info);
  const uint32_t va = 30 + reg::kMmuDebugInfo_VaWidth.take(info);
  const uint32_t pa = 30 + reg::kMmuDebugInfo_PaWidth.take(info);
  w.va_bits = va < 32 ? va : 32;   // the page table covers 32 bits (section 9.1)
  w.pa_bits = pa < kPteMaxPhysicalBits ? pa : kPteMaxPhysicalBits;
  return w;
}

MmuStatus Vc6V3dMmu::enable(uint64_t table_bus, uint64_t scratch_bus) {
  hub_.write32(reg::kMmuPtPaBase, static_cast<uint32_t>(table_bus >> kPageShift));
  hub_.write32(reg::kMmuCtl, reg::kMmuCtlEnable | reg::kMmuCtlPtInvalidEnable | reg::kMmuCtlPtInvalidAbort | reg::kMmuCtlPtInvalidInt |
                                 reg::kMmuCtlWriteViolationAbort | reg::kMmuCtlWriteViolationInt | reg::kMmuCtlCapExceededAbort |
                                 reg::kMmuCtlCapExceededInt);
  hub_.write32(reg::kMmuIllegalAddr, static_cast<uint32_t>(scratch_bus >> kPageShift) | reg::kMmuIllegalAddr_Enable.mask());
  hub_.write32(reg::kMmucControl, reg::kMmucControlEnable);
  return flush();
}

MmuStatus Vc6V3dMmu::flush() {
  hub_.write32(reg::kMmucControl, reg::kMmucControlFlush | reg::kMmucControlEnable);
  uint32_t last = 0;
  if (!hub_.poll32(reg::kMmucControl, reg::kMmucControlFlushing, 0, time_, kMmuTimeoutUs, kMmuPollUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? MmuStatus::Dead : MmuStatus::CacheFlushTimeout;
  }
  hub_.write32(reg::kMmuCtl, hub_.read32(reg::kMmuCtl) | reg::kMmuCtlTlbClear);
  if (!hub_.poll32(reg::kMmuCtl, reg::kMmuCtlTlbClearing, 0, time_, kMmuTimeoutUs, kMmuPollUs, &last)) [[unlikely]] {
    return last == 0xFFFFFFFFu ? MmuStatus::Dead : MmuStatus::TlbClearTimeout;
  }
  return MmuStatus::Ok;
}

MmuFault Vc6V3dMmu::take_fault(uint32_t hub_status, uint32_t va_bits) {
  MmuFault fault;
  fault.axi_id = hub_.read32(reg::kMmuVioId);
  const uint32_t address = hub_.read32(reg::kMmuVioAddr);
  fault.control = hub_.read32(reg::kMmuCtl);
  hub_.write32(reg::kMmuCtl, fault.control);   // writing it back with its own value clears the latched fault
  const uint32_t shift = va_bits > 32 ? va_bits - 32 : 0;
  fault.address = uint64_t{address} << shift;
  fault.client = axi_client(fault.axi_id, version_);
  fault.write_violation = (hub_status & reg::kHubIntMmuWrv) != 0;
  fault.page_invalid = (hub_status & reg::kHubIntMmuPti) != 0;
  fault.cap_exceeded = (hub_status & reg::kHubIntMmuCap) != 0;
  return fault;
}

void Vc6V3dMmu::disable() {
  hub_.write32(reg::kMmuCtl, 0);
  hub_.write32(reg::kMmucControl, 0);
}

// --- Vc6V3dAddressSpace

const char* map_error_name(Vc6V3dAddressSpace::MapError error) {
  using E = Vc6V3dAddressSpace::MapError;
  switch (error) {
    case E::None: return "ok";
    case E::NotReady: return "address space not set up";
    case E::BadRange: return "bad range";
    case E::OutOfAddresses: return "GPU address space full";
    case E::OutOfMemory: return "out of memory for page tables";
    case E::BeyondPhysicalLimit: return "memory beyond what the MMU can address";
  }
  return "?";
}

bool Vc6V3dAddressSpace::initialize() {
  shutdown();
  if (!scratch_.allocate(allocator_, kPageBytes, kPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  const uint64_t limit = uint64_t{1} << kPteMaxPhysicalBits;
  if (scratch_.bus() > limit - kPageBytes) [[unlikely]] {
    scratch_.release();
    return false;
  }
  scratch_.clean();
  if (!tables_.initialize(Vc6V3dPageFormat::shape(), false)) [[unlikely]] {
    scratch_.release();
    return false;
  }
  if (tables_.root() > limit - kTableBytes) [[unlikely]] {
    shutdown();
    return false;
  }
  // Pages 1 .. 1048575: page 0 is never handed out (address 0 means "disabled" to several hardware fields, section 7.1 step 5).
  if (!addresses_.reset(kPageBytes, kGpuSpaceBytes - kPageBytes)) [[unlikely]] {
    shutdown();
    return false;
  }
  mappings_ = 0;
  return true;
}

void Vc6V3dAddressSpace::shutdown() {
  tables_.shutdown();
  scratch_.release();
  (void)addresses_.reset(kPageBytes, kGpuSpaceBytes - kPageBytes);
  mappings_ = 0;
}

bool Vc6V3dAddressSpace::map_run(uint64_t gpu, uint64_t physical, uint64_t bytes, uint64_t flags) {
  return tables_.map(gpu, physical, bytes, flags) == driver::PageTableBuilder::Result::Done;
}

Vc6V3dAddressSpace::MapError Vc6V3dAddressSpace::map(uint64_t physical, uint64_t bytes, bool writeable, uint32_t* gpu_address) {
  if (!ready()) [[unlikely]] return MapError::NotReady;
  if (bytes == 0 || bytes > kGpuSpaceBytes || (physical & (kPageBytes - 1)) != 0) [[unlikely]] return MapError::BadRange;
  const uint64_t size = (bytes + kPageBytes - 1) & ~(kPageBytes - 1);
  const uint64_t limit = uint64_t{1} << physical_bits_;
  if (physical > limit || limit - physical < size) [[unlikely]] return MapError::BeyondPhysicalLimit;
  // Section 9.4: the placement that lets big and super pages be used.
  uint64_t alignment = kPageBytes;
  if (large_pages_) alignment = size >= kSuperPageBytes ? kSuperPageBytes : size >= kBigPageBytes ? kBigPageBytes : kPageBytes;
  const Optional<uint64_t> placed = addresses_.allocate(size, alignment);
  if (!placed.has_value()) return MapError::OutOfAddresses;   // full: an ordinary outcome
  const uint64_t gpu = placed.value();
  const uint64_t base_flags = writeable ? kMapWriteable : 0;
  // Runs of one page size: a super page where 1 MiB of GPU and physical address are both aligned and present, else a big page, else 4 KiB pages
  // (section 9.2: every entry of a big or super page is written, each with the size bit and its own frame).
  uint64_t done = 0;
  bool ok = true;
  while (done < size) {
    const uint64_t g = gpu + done, p = physical + done, left = size - done;
    uint64_t run = kPageBytes, flags = base_flags;
    if (large_pages_ && ((g | p) & (kSuperPageBytes - 1)) == 0 && left >= kSuperPageBytes) {
      run = left & ~(kSuperPageBytes - 1);
      flags |= kMapSuperPage;
    } else if (large_pages_ && ((g | p) & (kBigPageBytes - 1)) == 0 && left >= kBigPageBytes) {
      run = kBigPageBytes;
      flags |= kMapBigPage;
    } else {
      // Plain pages up to the next point where a larger page could start.
      const uint64_t next = large_pages_ ? ((g + kBigPageBytes) & ~(kBigPageBytes - 1)) - g : left;
      run = next < left ? next : left;
    }
    if (!map_run(g, p, run, flags)) [[unlikely]] {
      ok = false;
      break;
    }
    done += run;
  }
  if (!ok) [[unlikely]] {
    if (done != 0) (void)tables_.unmap(gpu, done);
    (void)addresses_.release(gpu);
    return MapError::OutOfMemory;
  }
  ++mappings_;
  *gpu_address = static_cast<uint32_t>(gpu);
  return MapError::None;
}

bool Vc6V3dAddressSpace::unmap(uint32_t gpu_address) {
  const Optional<RangeAllocator<kMaxMappings>::Range> range = addresses_.allocation_containing(gpu_address);
  if (!range.has_value() || range.value().start != gpu_address) [[unlikely]] return false;
  if (!tables_.unmap(range.value().start, range.value().bytes)) [[unlikely]] return false;
  if (!addresses_.release(gpu_address)) [[unlikely]] return false;
  --mappings_;
  return true;
}

uint32_t Vc6V3dAddressSpace::entry(uint32_t gpu_address) const {
  uint64_t value = 0;
  uint32_t level = 0;
  if (!tables_.entry_for(gpu_address, &value, &level)) return 0;
  return static_cast<uint32_t>(value);
}

}  // namespace hardware::vc6_v3d
