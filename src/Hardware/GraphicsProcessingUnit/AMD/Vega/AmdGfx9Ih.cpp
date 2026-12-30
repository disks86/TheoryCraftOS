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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Ih.hpp"

namespace hardware::amd_gfx9 {

using namespace ih_reg;

namespace {

constexpr uint32_t kIvBytes = amd_core::kIvBytes;
constexpr uint8_t kClientIh = 0x00;

constexpr uint32_t log2_u32(uint32_t value) { return 31u - static_cast<uint32_t>(__builtin_clz(value)); }
constexpr bool power_of_two(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }

}  // namespace

IhVariant ih_variant(Chip chip) {
  // OSSSYS 4.2.x and 4.4.x are the Vega 20 variant (14.1).
  const uint32_t mm = chip_info(chip).ip.osssys >> 16;
  return (mm == 0x0402 || mm == 0x0404) ? IhVariant::kVega20 : IhVariant::kVega10;
}

bool ih_ring_present(Chip chip, uint32_t ring) {
  if (ring == 0) return true;
  if (ring >= kIhRingCount) return false;
  // Vega 10 variant: rings 1 and 2 on discrete chips only. Vega 20 variant: ring 1 always, ring 2 except on OSSSYS 4.4.2 / 4.4.5, which
  // no chip of this document has.
  if (ih_variant(chip) == IhVariant::kVega10) return !chip_info(chip).apu;
  const uint32_t osssys = chip_info(chip).ip.osssys;
  if (ring == 2 && (osssys == ip_version(4, 4, 2) || osssys == ip_version(4, 4, 5))) return false;
  return true;
}

bool ih_has_retry_cam(Chip chip) { return ih_variant(chip) == IhVariant::kVega20; }

IhProfile ih_profile(Chip chip) {
  IhProfile p;
  p.variant = ih_variant(chip);
  for (uint32_t i = 0; i < kIhRingCount; ++i) p.ring_present[i] = ih_ring_present(chip, i);
  p.chicken = chip == Chip::kAldebaran ? kChickenAldebaran : kChicken;
  p.retry_int_cam_cntl = chip == Chip::kAldebaran ? kRetryIntCamCntlAldebaran : kRetryIntCamCntl;
  const uint32_t osssys = chip_info(chip).ip.osssys;
  p.gpa = osssys == ip_version(4, 3, 0) ? IhGpaRule::kBusRings : osssys == ip_version(4, 2, 1) ? IhGpaRule::kDirectLoad : IhGpaRule::kNever;
  return p;
}

IhProfile ih_profile_mi300() {
  IhProfile p;
  p.variant = IhVariant::kVega20;
  p.ring_present[0] = true;
  p.ring_present[1] = true;
  p.ring_present[2] = false;                          // OSSSYS 4.4.2 has no ring-2 registers (Vega.Mi300.md 6.2)
  p.chicken = kChickenAldebaran;                      // 0x18D on OSSSYS 4.4.x
  p.retry_int_cam_cntl = kRetryIntCamCntlAldebaran;   // 0xEA on OSSSYS 4.4.x
  p.gpa = IhGpaRule::kBusRings;
  p.gpa_bare_metal_only = true;
  return p;
}

uint32_t ih_ring_bytes(uint32_t ring) {
  switch (ring) {
    case 0: return kIhRing0Bytes;
    case 1: return kIhRing1Bytes;
    case 2: return kIhRing2Bytes;
    default: return 0;
  }
}

IhRingRegisterIndices ih_ring_registers(IhVariant variant, uint32_t ring) {
  // 14.1: the variants agree on ring 0 and differ from ring 1 on.
  if (ring == 0) return {0x80, 0x81, 0x82, 0x83, 0x84, 0x87};
  if (variant == IhVariant::kVega10) {
    if (ring == 1) return {0x88, 0x89, 0x8A, 0x8B, 0x8C, 0x8F};
    return {0x90, 0x91, 0x92, 0x93, 0x94, 0x97};
  }
  if (ring == 1) return {0x8C, 0x8D, 0x8E, 0x8F, 0x90, 0x93};
  return {0x98, 0x99, 0x9A, 0x9B, 0x9C, 0x9F};
}

AmdGfx9Ih::~AmdGfx9Ih() { release_slots(); }

void AmdGfx9Ih::release_slots() {
  for (Ring& r : rings_) {
    if (r.rptr_slot != kNoSlot) wb_.free(r.rptr_slot);
    if (r.wptr_slot != kNoSlot) wb_.free(r.wptr_slot);
    r.rptr_slot = r.wptr_slot = kNoSlot;
  }
}

bool AmdGfx9Ih::write_cntl(uint32_t ring, uint32_t value) {
  // 13.2a: a VF writes IH_RB_CNTL* through the PSP (the Vega 20 variant only when the host says the IH registers are indirect).
  const bool through_psp =
      config_.virtual_function && (variant_ == IhVariant::kVega10 || config_.ih_registers_indirect);
  if (through_psp) {
    constexpr uint32_t kIds[kIhRingCount] = {kPspRegIhRbCntl, kPspRegIhRbCntlRing1, kPspRegIhRbCntlRing2};
    return platform_ != nullptr && platform_->psp_program_register(kIds[ring], value);
  }
  mmio_.write(word(ih_ring_registers(variant_, ring).cntl), value);
  return true;
}

uint32_t AmdGfx9Ih::cntl_value(uint32_t ring, const Ring& r) const {
  // 14.1 field table, RB_ENABLE and ENABLE_INTR 0 until the enable step.
  uint32_t value = mmio_.read(word(r.regs.cntl));
  value &= ~(kRbEnable | kRbSizeMask | kRbGpuTsEnable | kWptrWritebackEnable | kRbFullDrainEnable | kWptrOverflowEnable | kEnableIntr |
             kMcSnoop | kRptrRearm | kMcRo | kMcVmidMask | kMcSpaceMask | kWptrOverflowClear);
  value |= log2_u32(r.bytes / 4) << kRbSizeShift;
  value |= kWptrWritebackEnable | kWptrOverflowEnable | kMcSnoop | kWptrOverflowClear;
  if (ring == 1) value |= kRbFullDrainEnable;
  if (ring == 0 && config_.msi) value |= kRptrRearm;
  value |= (r.bus ? kMcSpaceBusAddress : kMcSpaceMcAddress) << kMcSpaceShift;
  return value;
}

IhStatus AmdGfx9Ih::init(const IhConfig& config, ArrayView<const IhRingMemory> rings, IAmdGfx9IhPlatform& platform) {
  if (enabled_) {
    const IhStatus off = disable();
    if (off != IhStatus::kOk) [[unlikely]] return off;
  }
  release_slots();
  // Check everything before the first register write.
  if ((config.use_doorbells && doorbells_ == nullptr) || (config.dummy_page_bus_address & 0xFF) != 0 ||
      (config.dummy_page_bus_address >> 40) != 0) [[unlikely]] {
    return IhStatus::kBadConfig;
  }
  Ring planned[kIhRingCount];
  for (uint32_t i = 0; i < kIhRingCount; ++i) {
    if (!profile_.ring_present[i]) continue;
    if (i >= rings.size()) [[unlikely]] return IhStatus::kBadConfig;
    const IhRingMemory& m = rings[i];
    const uint32_t bytes = ih_ring_bytes(i);
    if (!power_of_two(bytes) || m.memory.size() < bytes / 4 || (m.gpu_address & 0xFF) != 0 || (m.gpu_address >> 48) != 0) [[unlikely]] {
      return IhStatus::kBadConfig;
    }
    Ring& r = planned[i];
    r.present = true;
    r.memory = m.memory.first(bytes / 4);
    r.gpu = m.gpu_address;
    r.bus = m.bus_address;
    r.bytes = bytes;
    r.mask = bytes - 1;
    r.doorbell_dword = ih_ring_doorbell_dword(config.ih_doorbell_index, i);
    r.regs = ih_ring_registers(variant_, i);
  }
  // Write-back slots: a read-pointer slot per ring, the write-pointer slot of ring 0.
  for (uint32_t i = 0; i < kIhRingCount; ++i) {
    if (!planned[i].present) continue;
    const Optional<uint32_t> rptr = wb_.allocate();
    if (!rptr) [[unlikely]] {
      for (Ring& r : planned) {
        if (r.rptr_slot != kNoSlot) wb_.free(r.rptr_slot);
        if (r.wptr_slot != kNoSlot) wb_.free(r.wptr_slot);
      }
      return IhStatus::kNoWriteback;
    }
    planned[i].rptr_slot = rptr.value();
    if (i == 0) {
      const Optional<uint32_t> wptr = wb_.allocate();
      if (!wptr) [[unlikely]] {
        for (Ring& r : planned) {
          if (r.rptr_slot != kNoSlot) wb_.free(r.rptr_slot);
        }
        return IhStatus::kNoWriteback;
      }
      planned[0].wptr_slot = wptr.value();
    }
  }
  config_ = config;
  platform_ = &platform;
  for (uint32_t i = 0; i < kIhRingCount; ++i) rings_[i] = planned[i];
  for (Ring& r : rings_) {
    if (!r.present) continue;
    for (uint32_t& w : r.memory) w = 0;
    wb_.write(r.rptr_slot, 0);
    if (r.wptr_slot != kNoSlot) wb_.write(r.wptr_slot, 0);
  }

  auto undo = [this](IhStatus status) {
    (void)disable();
    (void)nbio_.ih_doorbell_range(config_.ih_doorbell_index, false);
    release_slots();
    for (Ring& r : rings_) r = Ring();
    return status;
  };

  // Step 1.
  const IhStatus off = disable();
  if (off != IhStatus::kOk) [[unlikely]] return undo(off);
  // Step 2.
  if (!nbio_.ih_interrupt_control(config.dummy_page_bus_address)) [[unlikely]] return undo(IhStatus::kNbioFailed);
  // Step 3: GPA mode.
  const bool gpa = ((profile_.gpa == IhGpaRule::kBusRings && rings_[0].bus) ||
                    (profile_.gpa == IhGpaRule::kDirectLoad && config.direct_firmware_load)) &&
                   !(profile_.gpa_bare_metal_only && config.virtual_function);
  if (gpa) (void)mmio_.update(word(profile_.chicken), kChickenMcSpaceGpaEnable, kChickenMcSpaceGpaEnable);
  // Step 4.
  for (uint32_t i = 0; i < kIhRingCount; ++i) {
    Ring& r = rings_[i];
    if (!r.present) continue;
    mmio_.write(word(r.regs.base), static_cast<uint32_t>(r.gpu >> 8));
    mmio_.write(word(r.regs.base_hi), static_cast<uint32_t>(r.gpu >> 40) & 0xFF);
    if (!write_cntl(i, cntl_value(i, r))) [[unlikely]] return undo(IhStatus::kPspFailed);
    if (i == 0) {
      const uint64_t wb = wb_.gpu_address(r.wptr_slot);
      mmio_.write(word(kRbWptrAddrLo), static_cast<uint32_t>(wb));
      mmio_.write(word(kRbWptrAddrHi), static_cast<uint32_t>(wb >> 32) & 0xFFFF);
    }
    mmio_.write(word(r.regs.wptr), 0);
    mmio_.write(word(r.regs.rptr), 0);
    mmio_.write(word(r.regs.doorbell_rptr), config.use_doorbells ? ((r.doorbell_dword & kDoorbellOffsetMask) | kDoorbellEnable) : 0);
  }
  // Step 5 (AmdGfx9Nbio writes nothing on a VF).
  if (!nbio_.ih_doorbell_range(config.ih_doorbell_index, config.use_doorbells)) [[unlikely]] {
    return undo(IhStatus::kNbioFailed);
  }
  // Step 6.
  if (!platform.enable_bus_mastering()) [[unlikely]] return undo(IhStatus::kBusMaster);
  // Step 7: the retry CAM of the Vega 20 variant.
  if (variant_ == IhVariant::kVega20) {
    mmio_.write(word(kDoorbellRetryCam), (ih_retry_cam_doorbell_dword(config.ih_doorbell_index) & kDoorbellOffsetMask) | kDoorbellEnable);
    (void)mmio_.update(word(profile_.retry_int_cam_cntl), kRetryIntCamEnable, kRetryIntCamEnable);
  }
  // Step 8: enable.
  for (uint32_t i = 0; i < kIhRingCount; ++i) {
    Ring& r = rings_[i];
    if (!r.present) continue;
    uint32_t value = mmio_.read(word(r.regs.cntl)) | kRbEnable | kRbGpuTsEnable;
    if (variant_ == IhVariant::kVega20) {
      if (!write_cntl(i, value & ~kWptrOverflowClear) || !write_cntl(i, value | kWptrOverflowClear)) [[unlikely]] {
        return undo(IhStatus::kPspFailed);
      }
      value &= ~kWptrOverflowClear;
      if (i == 0) value |= kEnableIntr;
      if (!write_cntl(i, value)) [[unlikely]] return undo(IhStatus::kPspFailed);
      r.sw_overflow = false;
    } else {
      if (i == 0) value |= kEnableIntr;
      if (!write_cntl(i, value)) [[unlikely]] return undo(IhStatus::kPspFailed);
    }
  }
  // Step 9.
  soft_ring_enabled_ = true;
  enabled_ = true;
  return IhStatus::kOk;
}

IhStatus AmdGfx9Ih::disable() {
  IhStatus status = IhStatus::kOk;
  for (uint32_t i = 0; i < kIhRingCount; ++i) {
    if (!profile_.ring_present[i]) continue;
    const IhRingRegisterIndices regs = ih_ring_registers(variant_, i);
    uint32_t value = mmio_.read(word(regs.cntl));
    value &= ~(kRbEnable | (i == 0 ? kEnableIntr : 0));
    value |= kRbGpuTsEnable;
    if (!write_cntl(i, value)) [[unlikely]] status = IhStatus::kPspFailed;
    mmio_.write(word(regs.rptr), 0);
    mmio_.write(word(regs.wptr), 0);
    Ring& r = rings_[i];
    __atomic_store_n(&r.rptr, 0u, __ATOMIC_RELAXED);
    if (r.rptr_slot != kNoSlot) wb_.write(r.rptr_slot, 0);
    if (r.wptr_slot != kNoSlot) wb_.write(r.wptr_slot, 0);
  }
  enabled_ = false;
  soft_ring_enabled_ = false;
  mmio_.time().delay_us(kIhDisableWaitUs);
  return status;
}

uint32_t AmdGfx9Ih::read_wptr(uint32_t ring) {
  Ring& r = rings_[ring];
  uint32_t wptr = 0;
  if (ring == 0) {
    wptr = wb_.read(r.wptr_slot);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);   // the entries are read after the pointer that announced them
  } else {
    wptr = mmio_.read(word(r.regs.wptr));
  }
  if ((wptr & kRbOverflow) == 0) return wptr & r.mask & ~(kIvBytes - 1);
  // 14.3 overflow: re-read the register, then skip the oldest entry and pulse WPTR_OVERFLOW_CLEAR. The Vega 20 variant on a VF marks
  // the ring overflowed in software instead.
  if (ring == 0) wptr = mmio_.read(word(r.regs.wptr));
  const uint32_t offset = wptr & r.mask & ~(kIvBytes - 1);
  if (variant_ == IhVariant::kVega20 && config_.virtual_function) {
    r.sw_overflow = true;
    return offset;
  }
  ++r.overflows;
  __atomic_store_n(&r.rptr, (offset + kIvBytes) & r.mask, __ATOMIC_RELAXED);
  const uint32_t cntl = mmio_.read(word(r.regs.cntl));
  (void)write_cntl(ring, cntl | kWptrOverflowClear);
  (void)write_cntl(ring, cntl & ~kWptrOverflowClear);
  return offset;
}

void AmdGfx9Ih::write_rptr(uint32_t ring) {
  Ring& r = rings_[ring];
  const uint32_t rptr = __atomic_load_n(&r.rptr, __ATOMIC_RELAXED);
  wb_.write(r.rptr_slot, rptr);
  amd_core::ring_write_barrier();
  if (!config_.use_doorbells || doorbells_ == nullptr) {
    mmio_.write(word(r.regs.rptr), rptr);
    return;
  }
  const uint64_t at = uint64_t{r.doorbell_dword} * 4;
  doorbells_->write32(at, rptr);
  if (!config_.virtual_function) return;
  // 14.3: on a VF the doorbell may be lost; check IH_RB_RPTR and ring again, up to 10 times.
  for (uint32_t n = 0; n < kIhVfRptrRetries; ++n) {
    const uint32_t seen = mmio_.read(word(r.regs.rptr));
    if (seen >= r.bytes || seen == rptr) return;
    doorbells_->write32(at, rptr);
  }
}

uint32_t AmdGfx9Ih::process_ring(uint32_t ring, const amd_core::AmdCoreIrqTable& table, bool* self_ring1, bool* self_ring2) {
  Ring& r = rings_[ring];
  if (!r.present) return 0;
  const uint32_t budget = r.bytes / kIvBytes;
  uint32_t handled = 0;
  IAmdGfx9FaultSink* sink = __atomic_load_n(&fault_sink_, __ATOMIC_ACQUIRE);
  uint32_t wptr = read_wptr(ring);
  uint32_t rptr = __atomic_load_n(&r.rptr, __ATOMIC_RELAXED);
  while (rptr != wptr && handled < budget) {
    // The filter compares with the last entry of the previous pass (AmdgpuCore.md 9.12 step 3).
    const uint64_t processed = __atomic_load_n(&r.processed_ts, __ATOMIC_RELAXED);
    uint64_t last_ts = processed;
    for (uint32_t n = 0; n < kIhEntriesPerPass && rptr != wptr && handled < budget; ++n) {
      const Optional<amd_core::IvEntry> iv = amd_core::decode_iv(ArrayView<const uint32_t>(r.memory.subview(rptr / 4, amd_core::kIvWords)));
      if (iv) {
        const amd_core::IvEntry& e = iv.value();
        last_ts = e.timestamp;
        if (ring == 0 && e.client == kClientIh && e.source == 0 && (e.ring_id == 1 || e.ring_id == 2)) {
          *(e.ring_id == 1 ? self_ring1 : self_ring2) = true;   // 14.3: "ring 1 / ring 2 has entries"
        } else if (sink != nullptr && sink->fault_entry(e, ring, processed)) {
          // a VM fault, handled by the fault path (9.7)
        } else if (!table.dispatch(e)) {
          ++unhandled_;
        }
      }
      rptr = (rptr + kIvBytes) & r.mask;
      __atomic_store_n(&r.rptr, rptr, __ATOMIC_RELAXED);
      ++handled;
    }
    __atomic_store_n(&r.processed_ts, last_ts, __ATOMIC_RELEASE);
    write_rptr(ring);
    wptr = read_wptr(ring);
    rptr = __atomic_load_n(&r.rptr, __ATOMIC_RELAXED);
  }
  return handled;
}

uint32_t AmdGfx9Ih::process_all(const amd_core::AmdCoreIrqTable& table) {
  if (!enabled_) [[unlikely]] return 0;
  if (__atomic_exchange_n(&busy_, true, __ATOMIC_ACQUIRE)) return 0;
  bool ring1 = false, ring2 = false;
  uint32_t handled = process_ring(0, table, &ring1, &ring2);
  bool unused1 = false, unused2 = false;
  if (ring1) handled += process_ring(1, table, &unused1, &unused2);
  if (ring2) handled += process_ring(2, table, &unused1, &unused2);
  __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
  return handled;
}

bool AmdGfx9Ih::pending() const {
  const Ring& r = rings_[0];
  if (!enabled_ || !r.present) return false;
  const uint32_t wptr = wb_.read(r.wptr_slot);
  return (wptr & kRbOverflow) != 0 || (wptr & r.mask & ~(kIvBytes - 1)) != __atomic_load_n(&r.rptr, __ATOMIC_RELAXED);
}

bool AmdGfx9Ih::last_written_timestamp(uint32_t ring, uint64_t* out) const {
  if (ring >= kIhRingCount || !enabled_) [[unlikely]] return false;
  const Ring& r = rings_[ring];
  if (!r.present) [[unlikely]] return false;
  const uint32_t raw = ring == 0 ? wb_.read(r.wptr_slot) : mmio_.read(word(r.regs.wptr));
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  const uint32_t wptr = raw & r.mask & ~(kIvBytes - 1);
  // The entry before the write pointer (a ring that was never written holds zeroed memory there: timestamp 0).
  const uint32_t last = (wptr - kIvBytes) & r.mask;
  const Optional<amd_core::IvEntry> iv = amd_core::decode_iv(ArrayView<const uint32_t>(r.memory.subview(last / 4, amd_core::kIvWords)));
  if (!iv) [[unlikely]] return false;
  *out = iv.value().timestamp;
  return true;
}

bool AmdGfx9Ih::interrupt_routine(void* context) {
  AmdGfx9Ih* self = static_cast<AmdGfx9Ih*>(context);
  if (!self->pending()) return false;
  if (self->work_ != nullptr) self->work_->signal();
  return true;
}

bool AmdGfx9Ih::attach(driver::IInterruptLines& lines, uint32_t line, driver::DeferredWork& work) {
  work_ = &work;
  return lines.attach(line, false, true, &interrupt_routine, this, "amdgpu-gfx9-ih");
}

void AmdGfx9Ih::detach(driver::IInterruptLines& lines, uint32_t line) { lines.detach(line, &interrupt_routine, this); }

}  // namespace hardware::amd_gfx9
