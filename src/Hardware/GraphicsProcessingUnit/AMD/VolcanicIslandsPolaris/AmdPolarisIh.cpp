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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"

namespace hardware::amd_polaris {
namespace {

// A dword the device writes (ring entries, the write-pointer shadow), read with one 32-bit load the compiler may not split, cache or
// reorder. Safe: `offset` is checked against the view and is a multiple of 4, and every view handed in here starts 4-byte aligned (DMA
// blocks are page aligned; the shadows sit at multiples of 4 in them), so the pointer is aligned and points into live memory.
uint32_t load_device_dword(ByteView view, uint64_t offset) {
  ByteView word;
  if ((offset & 3) != 0 || !view.try_subview(offset, 4, &word) || (reinterpret_cast<uintptr_t>(word.data()) & 3) != 0) [[unlikely]] return 0;
  // Little-endian device data on a little-endian CPU (every target of this OS).
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(word.data()), __ATOMIC_ACQUIRE);
}

constexpr uint32_t kWptrOffsetMask = reg::kIhRbWptr_Offset.mask();   // bits 17:2: a byte offset
constexpr uint32_t kWptrOverflow = reg::kIhRbWptr_RbOverflow.mask();

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- memory

bool AmdPolarisIhMemory::allocate_tonga(allocators::IAllocator& allocator, uint64_t dummy_page) {
  release();
  if (!block_.allocate(allocator, kIhRingBytes + 8, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  config_ = IhRingConfig{};
  config_.ring = block_.view().first(kIhRingBytes);
  config_.ring_address = block_.bus();
  config_.wptr_shadow = block_.view().subview(kIhRingBytes, 4);
  config_.wptr_address = block_.bus() + kIhRingBytes;
  config_.dummy_page = dummy_page;
  config_.doorbell = true;
  return true;
}

VmResult AmdPolarisIhMemory::allocate_carrizo(allocators::IAllocator& allocator, AmdPolarisGart& gart, uint64_t dummy_page) {
  release();
  const uint64_t bytes = kIhRingBytes + kGpuPageBytes;
  if (!block_.allocate(allocator, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return VmResult::OutOfMemory;
  const Optional<uint64_t> slot = gart.allocate(bytes);
  if (!slot.has_value()) [[unlikely]] {
    block_.release();
    return VmResult::NoSpace;
  }
  const VmResult mapped = gart.map(slot.value(), block_.bus(), bytes, pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable);
  if (mapped != VmResult::Done) [[unlikely]] {
    (void)gart.release(slot.value());
    block_.release();
    return mapped;
  }
  gart_ = &gart;
  gart_address_ = slot.value();
  gart_bytes_ = bytes;
  config_ = IhRingConfig{};
  config_.ring = block_.view().first(kIhRingBytes);
  config_.ring_address = slot.value();
  config_.wptr_shadow = block_.view().subview(kIhRingBytes, 4);
  config_.wptr_address = slot.value() + kIhRingBytes;
  config_.dummy_page = dummy_page;
  config_.doorbell = false;
  return VmResult::Done;
}

void AmdPolarisIhMemory::release() {
  if (gart_) {
    (void)gart_->unmap(gart_address_, gart_bytes_);
    (void)gart_->release(gart_address_);
    gart_ = nullptr;
  }
  block_.release();
  config_ = IhRingConfig{};
}

// ------------------------------------------------------------------------------------------------------------------- sources

bool AmdPolarisIhSources::add(uint32_t source, const IhHandler* handler) {
  if (source > 255 || !handler || !handler->routine) [[unlikely]] return false;
  const IhHandler* expected = nullptr;
  return __atomic_compare_exchange_n(&handlers_[source], &expected, handler, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void AmdPolarisIhSources::remove(uint32_t source) {
  if (source > 255) [[unlikely]] return;
  __atomic_store_n(&handlers_[source], nullptr, __ATOMIC_RELEASE);
}

void AmdPolarisIhSources::dispatch(const IhEntry& entry) {
  const IhHandler* handler = __atomic_load_n(&handlers_[entry.source & 0xFF], __ATOMIC_ACQUIRE);
  if (!handler) {
    __atomic_fetch_add(&unhandled_, 1, __ATOMIC_RELAXED);
    return;
  }
  handler->routine(handler->context, entry);
}

// ------------------------------------------------------------------------------------------------------------------- the ring

bool AmdPolarisIh::program(const IhRingConfig& config) {
  const uint64_t bytes = config.ring.size();
  if (bytes < 256 || (bytes & (bytes - 1)) != 0 || bytes > (uint64_t{1} << 18) || (config.ring_address & 0xFF) != 0 ||
      (config.wptr_address & 3) != 0 || config.wptr_address >= kMcAddressLimit || config.wptr_shadow.size() < 4 ||
      (config.dummy_page & 0xFF) != 0) [[unlikely]] {
    return false;
  }
  kernel::ScopedMutex guard(mutex_);
  const bool cz = carrizo_form();
  // 1.
  {
    if (cz) {
      access_.update(reg::kIhRbCntl, reg::kIhRbCntl_RbEnable.mask(), 0);
      access_.update(reg::kIhCntl, ihcz::kIhCntl_EnableIntr.mask(), 0);
    } else {
      access_.update(reg::kIhRbCntl, reg::kIhRbCntl_RbEnable.mask() | reg::kIhRbCntl_EnableIntr.mask(), 0);
    }
    access_.write(reg::kIhRbRptr, 0);
    access_.write(reg::kIhRbWptr, 0);
  }
  // 2, 3, 4.
  access_.write(reg::kInterruptCntl2, static_cast<uint32_t>(config.dummy_page >> 8));
  access_.update(reg::kInterruptCntl, reg::kInterruptCntl_IhDummyRdOverride.mask() | reg::kInterruptCntl_IhReqNonsnoopEn.mask(), 0);
  access_.write(reg::kIhRbBase, static_cast<uint32_t>(config.ring_address >> 8));
  // 5 and 6 (swapped in the Carrizo form).
  const uint32_t size = static_cast<uint32_t>(__builtin_ctzll(bytes / 4));
  uint32_t cntl = reg::kIhRbCntl_WptrOverflowClear.mask() | reg::kIhRbCntl_RbSize.place(size) | reg::kIhRbCntl_WptrWritebackEnable.mask();
  if (cz) {
    cntl |= ihcz::kIhRbCntl_WptrOverflowEnable.mask();
  } else {
    cntl |= reg::kIhRbCntl_McVmid.place(0) | (config.msi ? reg::kIhRbCntl_RptrRearm.mask() : 0);
  }
  const uint32_t wptr_lo = static_cast<uint32_t>(config.wptr_address) & reg::kIhRbWptrAddrLo_Addr.mask();
  const uint32_t wptr_hi = static_cast<uint32_t>(config.wptr_address >> 32) & reg::kIhRbWptrAddrHi_Addr.mask();
  if (cz) {
    access_.write(reg::kIhRbWptrAddrLo, wptr_lo);
    access_.write(reg::kIhRbWptrAddrHi, wptr_hi);
    access_.write(reg::kIhRbCntl, cntl);
  } else {
    access_.write(reg::kIhRbCntl, cntl);
    access_.write(reg::kIhRbWptrAddrLo, wptr_lo);
    access_.write(reg::kIhRbWptrAddrHi, wptr_hi);
  }
  // 7.
  access_.write(reg::kIhRbRptr, 0);
  access_.write(reg::kIhRbWptr, 0);
  if (cz) {
    access_.update(reg::kIhCntl, ihcz::kIhCntl_McVmid.mask() | ihcz::kIhCntl_RptrRearm.mask(),
                   config.msi ? ihcz::kIhCntl_RptrRearm.mask() : 0);
  } else {
    // 8.
    const bool doorbell = config.doorbell && doorbells_ != nullptr &&
                          doorbells_->length() >= doorbell_offset(kIhDoorbellIndex) + kDoorbellBytes;
    access_.write(reg::kIhDoorbellRptr,
                  reg::kIhDoorbellRptr_Offset.place(kIhDoorbellIndex) | (doorbell ? reg::kIhDoorbellRptr_Enable.mask() : 0));
    use_doorbell_ = doorbell;
  }
  if (cz) use_doorbell_ = false;
  config_ = config;
  mask_ = static_cast<uint32_t>(bytes - 1);
  __atomic_store_n(&rptr_, 0, __ATOMIC_RELEASE);
  programmed_ = true;
  return true;
}

void AmdPolarisIh::enable() {
  kernel::ScopedMutex guard(mutex_);
  if (!programmed_) [[unlikely]] return;
  if (carrizo_form()) {
    access_.update(reg::kIhCntl, ihcz::kIhCntl_EnableIntr.mask(), ihcz::kIhCntl_EnableIntr.mask());
    access_.update(reg::kIhRbCntl, reg::kIhRbCntl_RbEnable.mask(), reg::kIhRbCntl_RbEnable.mask());
  } else {
    const uint32_t bits = reg::kIhRbCntl_RbEnable.mask() | reg::kIhRbCntl_EnableIntr.mask();
    access_.update(reg::kIhRbCntl, bits, bits);
  }
}

void AmdPolarisIh::disable() {
  kernel::ScopedMutex guard(mutex_);
  if (carrizo_form()) {
    access_.update(reg::kIhRbCntl, reg::kIhRbCntl_RbEnable.mask(), 0);
    access_.update(reg::kIhCntl, ihcz::kIhCntl_EnableIntr.mask(), 0);
  } else {
    access_.update(reg::kIhRbCntl, reg::kIhRbCntl_RbEnable.mask() | reg::kIhRbCntl_EnableIntr.mask(), 0);
  }
  access_.write(reg::kIhRbRptr, 0);
  access_.write(reg::kIhRbWptr, 0);
  __atomic_store_n(&rptr_, 0, __ATOMIC_RELEASE);
  programmed_ = false;
}

bool AmdPolarisIh::pending() const {
  if (!__atomic_load_n(&programmed_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t wptr = load_device_dword(config_.wptr_shadow, 0);
  return ((wptr & kWptrOverflow) != 0) | (((wptr & kWptrOffsetMask) & mask_) != read_pointer());
}

uint32_t AmdPolarisIh::ring_word(uint32_t offset) const { return load_device_dword(config_.ring, offset & mask_); }

uint32_t AmdPolarisIh::write_pointer() {
  driver::dma_invalidate(config_.wptr_shadow);
  uint32_t wptr = load_device_dword(config_.wptr_shadow, 0);
  if ((wptr & kWptrOverflow) != 0) {
    // Handling step 1: confirm in the register; still set, drop all but the newest entries and pulse WPTR_OVERFLOW_CLEAR.
    wptr = access_.read(reg::kIhRbWptr);
    if ((wptr & kWptrOverflow) != 0) {
      wptr &= ~kWptrOverflow;
      __atomic_store_n(&rptr_, ((wptr & kWptrOffsetMask) + kIhEntryBytes) & mask_, __ATOMIC_RELEASE);
      __atomic_fetch_add(&overflows_, 1, __ATOMIC_RELAXED);
      const uint32_t clear = reg::kIhRbCntl_WptrOverflowClear.mask();
      access_.update(reg::kIhRbCntl, clear, clear);
      access_.update(reg::kIhRbCntl, clear, 0);
    }
  }
  return (wptr & kWptrOffsetMask) & mask_;
}

void AmdPolarisIh::publish_read_pointer(uint32_t rptr) {
  if (use_doorbell_) {
    doorbells_->write32(doorbell_offset(kIhDoorbellIndex), rptr);
  } else {
    access_.write(reg::kIhRbRptr, rptr);
  }
}

uint32_t AmdPolarisIh::process(AmdPolarisIhSources& sources) {
  kernel::ScopedMutex guard(mutex_);
  if (!programmed_) [[unlikely]] return 0;
  uint32_t handled = 0;
  uint32_t wptr = write_pointer();
  // At most two rings' worth of entries per call, so that a device that keeps writing (or keeps reporting overflow) cannot hold the
  // thread here; what is left stays pending() for the next call.
  const uint32_t limit = 2 * (mask_ / kIhEntryBytes + 1);
  while (handled < limit) {
    uint32_t rptr = read_pointer();
    if (rptr == wptr) break;
    driver::dma_invalidate(config_.ring);
    // Every entry up to the write pointer; a ring holds at most mask / 16 of them, which bounds the walk even for a corrupt pointer.
    for (uint32_t steps = 0; rptr != wptr && steps <= mask_ / kIhEntryBytes && handled < limit; ++steps) {
      const IhEntry entry = decode_ih_entry(ring_word(rptr), ring_word(rptr + 4), ring_word(rptr + 8));
      sources.dispatch(entry);
      ++handled;
      rptr = (rptr + kIhEntryBytes) & mask_;
    }
    __atomic_store_n(&rptr_, rptr, __ATOMIC_RELEASE);
    publish_read_pointer(rptr);
    wptr = write_pointer();
  }
  return handled;
}

// ------------------------------------------------------------------------------------------------------------------- source data

SqInterrupt decode_sq_interrupt(uint32_t data) {
  SqInterrupt out;
  out.encoding = static_cast<SqEncoding>(reg::kSqInterruptWordCmn_Encoding.take(data));
  out.se = reg::kSqInterruptWordCmn_SeId.take(data);
  if (out.encoding == SqEncoding::Auto) {
    out.conditions = data & 0xFF;
    return out;
  }
  out.data = reg::kSqInterruptWordWave_Data.take(data);
  out.sh = reg::kSqInterruptWordWave_ShId.take(data);
  out.privileged = reg::kSqInterruptWordWave_Priv.take(data) != 0;
  out.vmid = reg::kSqInterruptWordWave_VmId.take(data);
  out.wave = reg::kSqInterruptWordWave_WaveId.take(data);
  out.simd = reg::kSqInterruptWordWave_SimdId.take(data);
  out.cu = reg::kSqInterruptWordWave_CuId.take(data);
  return out;
}

SqEdcSource read_sq_edc_source(AmdPolarisAccess& access, uint32_t se, uint32_t sh, uint32_t cu) {
  uint32_t info = 0;
  {
    AmdPolarisAccess::GrbmSelection selection(access, se, sh, cu);
    info = access.read(reg::kSqEdcInfo);
  }
  const uint32_t source = reg::kSqEdcInfo_Source.take(info);
  return source <= 6 ? static_cast<SqEdcSource>(source) : SqEdcSource::Unknown;
}

const char* sq_edc_source_name(SqEdcSource source) {
  static constexpr const char* kNames[] = {"invalid", "instruction", "SGPR", "VGPR", "LDS", "GDS", "TA", "unknown"};
  return kNames[static_cast<uint32_t>(source) & 7];
}

const char* ih_source_name(uint32_t source) {
  switch (source) {
    case reg::kSrcSrbmReadTimeoutErr: return "SRBM read timeout";
    case reg::kSrcUvdSystemMessage: return "UVD system message";
    case reg::kSrcBifPfVfMsgbufValid: return "SR-IOV mailbox message";
    case reg::kSrcBifVfPfMsgbufAck: return "SR-IOV mailbox acknowledge";
    case reg::kSrcGfxPageInvFault: return "VM fault: page invalid";
    case reg::kSrcGfxMemProtFault: return "VM fault: protection";
    case reg::kSrcAcp: return "ACP";
    case reg::kSrcVceTrap: return "VCE trap";
    case reg::kSrcCpEndOfPipe: return "CP end of pipe";
    case reg::kSrcCpBadOpcode: return "CP bad opcode";
    case reg::kSrcCpPrivRegFault: return "CP privileged register";
    case reg::kSrcCpPrivInstrFault: return "CP privileged instruction";
    case reg::kSrcCpEccError: return "CP ECC error";
    case reg::kSrcSdmaTrap: return "SDMA trap";
    case reg::kSrcCgTssThermalLowToHigh: return "thermal low to high";
    case reg::kSrcCgTssThermalHighToLow: return "thermal high to low";
    case reg::kSrcSqInterruptMsg: return "SQ interrupt message";
    case reg::kSrcSdmaSrbmWrite: return "SDMA privileged register write";
    case reg::kSrcCgThermalTrig: return "thermal trip";
    default: return nullptr;
  }
}

}  // namespace hardware::amd_polaris
