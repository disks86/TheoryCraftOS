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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// 14.1 step 7: MC_WRREQ_CREDIT 0x10, MC_WR_CLEAN_CNT 0x10, MC_VMID 0.
constexpr uint32_t kIhCntlValue = (0x10u << g6::kIhCntl_McWrreqCreditShift) | (0x10u << g6::kIhCntl_McWrCleanCntShift) | (0u << g6::kIhCntl_McVmidShift);
static_assert(kIhCntlValue == 0x01080000);
constexpr uint32_t kCpKeptBits = g6::kCpIntCntlRing2_CntxBusyIntEnable.mask() | g6::kCpIntCntlRing2_CntxEmptyIntEnable.mask();
constexpr uint32_t kTimeStamp = g6::kCpIntCntlRing2_TimeStampIntEnable.mask();
constexpr uint32_t kDmaEngineStride = 0x800;
constexpr uint32_t kHpdPads = 6;
constexpr uint32_t kHpdStride = 0xC;
constexpr uint32_t kHpdPolarity = 1u << 8;
constexpr uint32_t kMecPipesPerMe = 4;

constexpr uint32_t log2_u32(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

// The IH writes the ring entries and then the write-pointer mirror behind the CPU's back. The mirror is read as one aligned 32-bit
// acquire load, so the value is never torn and the entry reads that follow cannot be moved before it. `word` is the first 4 bytes of
// the page-aligned mirror page (a live DmaBuffer), so the pointer is aligned and valid for the load.
uint32_t load_mirror_word(ConstByteView word) {
  static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "the mirror word is little-endian (14.1)");
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(word.data()), __ATOMIC_ACQUIRE);
}

}  // namespace

IhEntry decode_ih_entry(uint32_t w0, uint32_t w1, uint32_t w2) {
  IhEntry e;
  e.source_id = w0 & 0xFF;
  e.source_data = w1 & 0x0FFFFFFF;
  e.ring_id = w2 & 0xFF;
  e.vmid = (w2 >> 8) & 0xFF;
  e.pasid = w2 >> 16;
  return e;
}

const char* ih_source_name(IhSource source) {
  switch (source) {
    case IhSource::Unknown: return "unknown";
    case IhSource::VerticalBlank: return "vertical blank";
    case IhSource::VerticalLine: return "vertical line";
    case IhSource::PageFlip: return "page flip";
    case IhSource::Hotplug: return "hot plug";
    case IhSource::HotplugRx: return "hot plug short pulse";
    case IhSource::SrbmReadError: return "SRBM read error";
    case IhSource::Uvd: return "UVD";
    case IhSource::VmFault: return "VM fault";
    case IhSource::Vce: return "VCE";
    case IhSource::CpRing: return "CP ring";
    case IhSource::EndOfPipe: return "end of pipe";
    case IhSource::PrivilegedRegister: return "privileged register";
    case IhSource::PrivilegedInstruction: return "privileged instruction";
    case IhSource::DmaTrap: return "DMA trap";
    case IhSource::ThermalLowToHigh: return "thermal low to high";
    case IhSource::ThermalHighToLow: return "thermal high to low";
    case IhSource::GuiIdle: return "GUI idle";
    case IhSource::SdmaIllegal: return "SDMA illegal instruction";
  }
  return "?";
}

IhEvent decode_ih_event(Generation generation, const IhEntry& entry) {
  IhEvent event;
  event.entry = entry;
  const uint32_t id = entry.source_id, data = entry.source_data, ring = entry.ring_id;
  const bool gfx7 = generation == Generation::Gfx7;
  if (id >= 1 && id <= 6) {
    // 14.2: data 0 vertical blank, 1 vertical line; anything else is not a CRTC event.
    if (data <= 1) {
      event.source = data == 0 ? IhSource::VerticalBlank : IhSource::VerticalLine;
      event.crtc = static_cast<uint8_t>(id - 1);
    }
    return event;
  }
  if (id >= 8 && id <= 18 && (id & 1) == 0) {
    event.source = IhSource::PageFlip;
    event.crtc = static_cast<uint8_t>((id - 8) / 2);
    return event;
  }
  switch (id) {
    case 42:
      if (data < 6) {
        event.source = IhSource::Hotplug;
        event.pad = static_cast<uint8_t>(data);
      } else if (data < 12) {
        event.source = IhSource::HotplugRx;
        event.pad = static_cast<uint8_t>(data - 6);
      }
      break;
    case 96: event.source = IhSource::SrbmReadError; break;
    case 124: event.source = IhSource::Uvd; break;
    case 146:
    case 147: event.source = IhSource::VmFault; break;
    case 167:
      if (gfx7 && data <= 1) {
        event.source = IhSource::Vce;
        event.queue = static_cast<uint8_t>(data);
      }
      break;
    case 176:
    case 177:
    case 178:
      if (!gfx7) {
        event.source = IhSource::CpRing;
        event.ring = static_cast<uint8_t>(id - 176);
      } else if (id != 178) {
        event.source = IhSource::CpRing;   // the graphics ring and its IB: both mean ring 0
      }
      break;
    case 181:
      event.source = IhSource::EndOfPipe;
      if (gfx7) {
        event.engine = static_cast<uint8_t>((ring & 0x60) >> 5);
        event.pipe = static_cast<uint8_t>((ring & 0x18) >> 3);
        event.queue = static_cast<uint8_t>(ring & 0x7);
      } else if (ring <= 2) {
        event.ring = static_cast<uint8_t>(ring);
      } else {
        event.source = IhSource::Unknown;
      }
      break;
    case 184:
    case 185:
      event.source = id == 184 ? IhSource::PrivilegedRegister : IhSource::PrivilegedInstruction;
      if (gfx7) event.engine = static_cast<uint8_t>((ring & 0x60) >> 5);
      break;
    case 224:
      event.source = IhSource::DmaTrap;
      if (gfx7) {
        event.engine = static_cast<uint8_t>(ring & 3);
        event.queue = static_cast<uint8_t>((ring & 0xC) >> 2);
      }
      break;
    case 244:
      if (!gfx7) {
        event.source = IhSource::DmaTrap;
        event.engine = 1;
      }
      break;
    case 230: event.source = IhSource::ThermalLowToHigh; break;
    case 231: event.source = IhSource::ThermalHighToLow; break;
    case 233: event.source = IhSource::GuiIdle; break;
    case 241:
    case 247:
      if (gfx7) {
        event.source = IhSource::SdmaIllegal;
        event.engine = static_cast<uint8_t>(ring & 3);
        event.queue = static_cast<uint8_t>((ring & 0xC) >> 2);
      }
      break;
    default: break;
  }
  return event;
}

bool AmdSiIh::create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t ring_bytes, bool writeback, uint64_t dummy_bus) {
  destroy();
  if (ring_bytes < kMinRingBytes || ring_bytes > kMaxRingBytes || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return false;
  if ((dummy_bus & 0xFF) != 0 || dummy_bus >= kMcAddressLimit) [[unlikely]] return false;
  if (!ring_.allocate(allocator, ring_bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  const Optional<uint64_t> ring_gpu = gart.map_buffer(driver::dma_bus_address(ring_.view().data()), ring_bytes, true);
  if (!ring_gpu.has_value()) [[unlikely]] {
    ring_.release();
    return false;
  }
  if (writeback) {
    Optional<uint64_t> wptr_gpu;
    if (wptr_.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) {
      wptr_gpu = gart.map_buffer(driver::dma_bus_address(wptr_.view().data()), kPageBytes, true);
    }
    if (!wptr_gpu.has_value()) [[unlikely]] {
      wptr_.release();
      (void)gart.unmap_buffer(ring_gpu.value());
      ring_.release();
      return false;
    }
    wptr_gpu_ = wptr_gpu.value();
  }
  gart_ = &gart;
  ring_gpu_ = ring_gpu.value();
  ring_bytes_ = ring_bytes;
  dummy_bus_ = dummy_bus;
  rptr_ = 0;
  return true;
}

void AmdSiIh::destroy() {
  if (!gart_) return;
  disable();
  if (wptr_gpu_ != 0) (void)gart_->unmap_buffer(wptr_gpu_);
  (void)gart_->unmap_buffer(ring_gpu_);
  wptr_.release();
  ring_.release();
  gart_ = nullptr;
  ring_gpu_ = wptr_gpu_ = 0;
  ring_bytes_ = 0;
}

void AmdSiIh::disable() {
  (void)access_.update(g6::kIhCntl, g6::kIhCntl_EnableIntr.mask(), 0);
  (void)access_.update(g6::kIhRbCntl, g6::kIhRbCntl_IhRbEnable.mask(), 0);
  access_.write(g6::kIhRbRptr, 0);
  access_.write(g6::kIhRbWptr, 0);
  enabled_ = false;
  rptr_ = 0;
}

bool AmdSiIh::enable(bool msi) {
  if (!gart_) [[unlikely]] return false;
  disable();                                                                     // 1
  access_.write(g6::kInterruptCntl2, static_cast<uint32_t>(dummy_bus_ >> 8));    // 3
  (void)access_.update(g6::kInterruptCntl, g6::kInterruptCntl_IhDummyRdOverride.mask() | g6::kInterruptCntl_IhReqNonsnoopEn.mask(), 0);
  access_.write(g6::kIhRbBase, static_cast<uint32_t>(ring_gpu_ >> 8));         // 4
  uint32_t rb_cntl = g6::kIhRbCntl_IhWptrOverflowEnable.mask() | g6::kIhRbCntl_IhWptrOverflowClear.mask() |
                     (log2_u32(ring_bytes_ / 4) << g6::kIhRbCntl_IhIbSizeShift);   // 5
  if (wptr_gpu_ != 0) rb_cntl |= g6::kIhRbCntl_IhWptrWritebackEnable.mask();
  access_.write(g6::kIhRbCntl, rb_cntl);
  if (wptr_gpu_ != 0) {
    access_.write(g6::kIhRbWptrAddrLo, static_cast<uint32_t>(wptr_gpu_) & 0xFFFFFFFCu);
    access_.write(g6::kIhRbWptrAddrHi, static_cast<uint32_t>(wptr_gpu_ >> 32) & 0xFF);
  }
  access_.write(g6::kIhRbRptr, 0);                                               // 6
  access_.write(g6::kIhRbWptr, 0);
  access_.write(g6::kIhCntl, kIhCntlValue | (msi ? g6::kIhCntl_RptrRearm.mask() : 0));   // 7
  (void)access_.update(g6::kIhCntl, g6::kIhCntl_EnableIntr.mask(), g6::kIhCntl_EnableIntr.mask());   // 8
  (void)access_.update(g6::kIhRbCntl, g6::kIhRbCntl_IhRbEnable.mask(), g6::kIhRbCntl_IhRbEnable.mask());
  rptr_ = 0;
  enabled_ = true;
  return true;
}

uint32_t AmdSiIh::read_wptr() {
  if (wptr_gpu_ != 0) {
    const ConstByteView mirror = wptr_.view().first(4);
    driver::dma_invalidate(mirror);
    return load_mirror_word(mirror);
  }
  return access_.read(g6::kIhRbWptr);
}

uint32_t AmdSiIh::ring_word(uint32_t offset) const {
  ByteReader reader(ring_.view().subview(offset, 4));
  return reader.le32();
}

uint32_t AmdSiIh::process(IhHandler handler, void* context) {
  if (!enabled_ || !handler) [[unlikely]] return 0;
  bool expected = false;
  if (!__atomic_compare_exchange_n(&busy_, &expected, true, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
  const uint32_t mask = ring_bytes_ - 1;
  uint32_t handled = 0;
  uint32_t wptr = read_wptr();
  for (;;) {
    if ((wptr & g6::kIhRbWptr_RbOverflow.mask()) != 0) {
      // 14.2 step 2: entries were lost; carry on from the oldest one not overwritten and clear the overflow.
      const uint32_t at = wptr & ~g6::kIhRbWptr_RbOverflow.mask() & mask;
      rptr_ = (at + kIhEntryBytes) & mask;
      __atomic_fetch_add(&overflows_, 1, __ATOMIC_RELAXED);
      (void)access_.update(g6::kIhRbCntl, g6::kIhRbCntl_IhWptrOverflowClear.mask(), g6::kIhRbCntl_IhWptrOverflowClear.mask());
    }
    wptr = wptr & ~g6::kIhRbWptr_RbOverflow.mask() & mask & ~(kIhEntryBytes - 1);
    if (wptr == rptr_) break;
    driver::dma_invalidate(ring_.view());
    while (rptr_ != wptr) {
      const IhEntry entry = decode_ih_entry(ring_word(rptr_), ring_word(rptr_ + 4), ring_word(rptr_ + 8));
      handler(context, decode_ih_event(info_.generation, entry));
      rptr_ = (rptr_ + kIhEntryBytes) & mask;
      ++handled;
    }
    access_.write(g6::kIhRbRptr, rptr_);
    wptr = read_wptr();
  }
  __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
  return handled;
}

void AmdSiIh::disable_all_sources(IAmdSiDisplayStop* display) {
  const bool gfx7 = info_.generation == Generation::Gfx7;
  (void)access_.update(g6::kCpIntCntlRing0, ~kCpKeptBits, 0);
  if (!gfx7) {
    (void)access_.update(g6::kCpIntCntlRing1, ~kCpKeptBits, 0);
    (void)access_.update(g6::kCpIntCntlRing2, ~kCpKeptBits, 0);
  } else {
    for (uint32_t pipe = 0; pipe < uint32_t{info_.mec_count} * kMecPipesPerMe; ++pipe) access_.write(g7::kCpMe1Pipe0IntCntl + 4 * pipe, 0);
  }
  for (uint32_t engine = 0; engine < 2; ++engine) {
    const uint32_t cntl = (gfx7 ? g7::kSdma0Cntl : g6::kDmaCntl) + engine * kDmaEngineStride;
    (void)access_.update(cntl, g6::kDmaCntl_TrapEnable.mask(), 0);
  }
  access_.write(g6::kGrbmIntCntl, 0);
  access_.write(g6::kSrbmIntCntl, 0);
  if (has_display(info_)) {
    for (uint32_t pad = 0; pad < kHpdPads; ++pad) (void)access_.update(g6::kDcHpd1IntControl + kHpdStride * pad, ~kHpdPolarity, 0);
    if (display) display->mask_interrupts();
  }
}

bool AmdSiIh::set_ring_fence_interrupt(uint32_t ring, bool on) {
  const uint32_t rings = info_.generation == Generation::Gfx6 ? 3 : 1;
  if (ring >= rings) [[unlikely]] return false;
  (void)access_.update(g6::kCpIntCntlRing0 + 4 * ring, kTimeStamp, on ? kTimeStamp : 0);
  return true;
}

bool AmdSiIh::set_privileged_interrupts(bool on) {
  if (info_.generation != Generation::Gfx7) [[unlikely]] return false;
  const uint32_t bits = g7::kCpIntCntlRing0_PrivRegIntEnable.mask() | g7::kCpIntCntlRing0_PrivInstrIntEnable.mask();
  (void)access_.update(g7::kCpIntCntlRing0, bits, on ? bits : 0);
  return true;
}

bool AmdSiIh::set_compute_fence_interrupt(uint32_t me, uint32_t pipe, bool on) {
  if (info_.generation != Generation::Gfx7 || me == 0 || me > info_.mec_count || pipe >= kMecPipesPerMe) [[unlikely]] return false;
  const uint32_t bit = g7::kCpMe2Pipe3IntCntl_TimeStampIntEnable.mask();
  (void)access_.update(g7::kCpMe1Pipe0IntCntl + 4 * ((me - 1) * kMecPipesPerMe + pipe), bit, on ? bit : 0);
  return true;
}

bool AmdSiIh::set_dma_trap(uint32_t engine, bool on) {
  if (engine > 1) [[unlikely]] return false;
  const uint32_t cntl = (info_.generation == Generation::Gfx7 ? g7::kSdma0Cntl : g6::kDmaCntl) + engine * kDmaEngineStride;
  (void)access_.update(cntl, g6::kDmaCntl_TrapEnable.mask(), on ? g6::kDmaCntl_TrapEnable.mask() : 0);
  return true;
}

void AmdSiIh::set_thermal_interrupts(bool low_to_high, bool high_to_low) {
  // Masks are 1 = masked: "low to high" is the high threshold (THERM_INT_MASK_HIGH), "high to low" the low one.
  const uint32_t high = g6::kCgThermalInt_ThermIntMaskHigh.mask(), low = g6::kCgThermalInt_ThermIntMaskLow.mask();
  const uint32_t masked = (low_to_high ? 0 : high) | (high_to_low ? 0 : low);
  if (info_.generation == Generation::Gfx6) {
    (void)access_.update(g6::kCgThermalInt, high | low, masked);
  } else if (!info_.apu) {
    (void)access_.smc_update(g7::kCgThermalInt, high | low, masked);
  } else {
    static_assert(g7::kCgThermalIntCtrl_ThermInthMask.shift == 24 && g7::kCgThermalIntCtrl_ThermIntlMask.shift == 25);
    (void)access_.smc_update(g7::kCgThermalIntCtrl, high | low, masked);
  }
}

void AmdSiIh::set_srbm_read_error(bool on) { access_.write(g6::kSrbmIntCntl, on ? 1u : 0u); }
void AmdSiIh::acknowledge_srbm_read_error() { access_.write(g6::kSrbmIntAck, 1u); }

}  // namespace hardware::amd_si
