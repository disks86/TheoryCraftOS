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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

// ---------------------------------------------------------------- chipset flush (6.6)

IntelMemChipsetFlush::IntelMemChipsetFlush(IntelMemUncore& uncore, driver::ITimeSource& time) : uncore_(uncore), time_(time) {}

bool IntelMemChipsetFlush::needed() const { return uncore_.device().graphics_version < 600; }

MemStatus IntelMemChipsetFlush::setup(driver::IRegisterSpace& bridge, uint64_t free_bus_page, uint64_t* page) {
  *page = 0;
  const IntelMemDevice& d = uncore_.device();
  if (d.graphics_version < 300 || !needed()) return MemStatus::Ok;
  const bool wide = !(d.platform == Platform::I915G || d.platform == Platform::I915GM || d.platform == Platform::I945G || d.platform == Platform::I945GM);
  uint64_t value = 0;
  if (wide) {
    const uint32_t low = bridge.read32(kI965IfpAddr), high = bridge.read32(kI965IfpAddr + 4);
    if (low == 0xFFFFFFFFu && high == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    value = (uint64_t{high} << 32) | low;
  } else {
    const uint32_t low = bridge.read32(kI915IfpAddr);
    if (low == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    value = low;
  }
  if ((value & 1u) == 0) {
    const uint64_t limit = wide ? (uint64_t{1} << 36) : (uint64_t{1} << 32);
    if (free_bus_page == 0 || (free_bus_page & 0xFFF) != 0 || free_bus_page >= limit) [[unlikely]] return MemStatus::BadArgument;
    value = free_bus_page | 1u;
    if (wide) {
      bridge.write32(kI965IfpAddr + 4, static_cast<uint32_t>(value >> 32));
      bridge.write32(kI965IfpAddr, static_cast<uint32_t>(value));
    } else {
      bridge.write32(kI915IfpAddr, static_cast<uint32_t>(value));
    }
  }
  *page = value & ~uint64_t{0xFFF};
  return MemStatus::Ok;
}

MemStatus IntelMemChipsetFlush::flush(ConstByteView written) {
  const uint32_t v = uncore_.device().graphics_version;
  if (v >= 600) return MemStatus::Ok;   // 6.6: gen 6 and later have no chipset write buffers to flush
  if (v < 300) {
    driver::dma_clean(written);   // the CPU's caches first
    uint32_t hic = 0;
    if (!uncore_.read32(kI830Hic, &hic)) [[unlikely]] return MemStatus::NoWake;
    if (hic == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (!uncore_.write32(kI830Hic, hic | kHicFlush)) [[unlikely]] return MemStatus::NoWake;
    const bool done = driver::IRegisterSpace::poll(time_, kHicTimeoutUs, kHicPollUs, [&] { return (uncore_.raw_read32(kI830Hic) & kHicFlush) == 0; });
    return done ? MemStatus::Ok : MemStatus::Timeout;
  }
  if (!page_) [[unlikely]] return MemStatus::NotReady;
  driver::dma_clean(written);
  page_->write32(0, 1);
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- TLB invalidation (9.6)

IntelMemTlb::IntelMemTlb(IntelMemUncore& uncore, IntelMemMcr* mcr, IntelMemChipsetFlush* flush) : uncore_(uncore), mcr_(mcr), flush_(flush) {}

MemStatus IntelMemTlb::write(uint32_t offset, uint32_t value, bool multicast) {
  if (multicast) {
    if (!mcr_) [[unlikely]] return MemStatus::NotReady;
    return mcr_->write_multicast(offset, value);
  }
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelMemTlb::wait_clear(uint32_t offset, uint32_t bit, bool multicast) {
  MemStatus failure = MemStatus::Ok;
  auto clear = [&] {
    uint32_t value = 0;
    const MemStatus st = multicast ? mcr_->read(offset, &value) : (uncore_.read32(offset, &value) ? MemStatus::Ok : MemStatus::NoWake);
    if (st != MemStatus::Ok) [[unlikely]] {
      failure = st;
      return true;   // stop polling: the failure is reported
    }
    if (value == 0xFFFFFFFFu) [[unlikely]] {
      failure = MemStatus::Dead;
      return true;
    }
    return (value & bit) == 0;
  };
  // Busy-poll 100 us, then up to 4 ms.
  if (driver::IRegisterSpace::poll(uncore_.time(), kBusyPollUs, 1, clear)) return failure;
  if (driver::IRegisterSpace::poll(uncore_.time(), kTimeoutUs, 10, clear)) return failure;
  return MemStatus::Timeout;
}

MemStatus IntelMemTlb::invalidate_ggtt(bool wc_mapping, bool guc_running) {
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  if (v < 300) return MemStatus::Ok;   // gen 2: entries are written through the uncached register BAR; 9.6 lists no action
  if (v < 600) {
    if (!flush_) [[unlikely]] return MemStatus::NotReady;
    if (!uncore_.write32(kGfxFlushControl, 0)) [[unlikely]] return MemStatus::NoWake;
    return flush_->flush();
  }
  if (v < 800 || wc_mapping) {
    if (!uncore_.write32(kGfxFlushControlGen6, 1)) [[unlikely]] return MemStatus::NoWake;
    uint32_t posting = 0;
    if (!uncore_.read32(kGfxFlushControlGen6, &posting)) [[unlikely]] return MemStatus::NoWake;
  }
  if (guc_running && v >= 900) {
    const uint32_t reg = v >= 1200 ? kGen12GucTlbInv : kGen8Gtcr;
    if (!uncore_.write32(reg, 1)) [[unlikely]] return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

MemStatus IntelMemTlb::invalidate_engine_cs(uint32_t engine_base) {
  const uint32_t v = uncore_.device().graphics_version;
  if (v < 600 || v >= 800) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t bits = kInstpmTlbInvalidate | kInstpmSyncFlush;
  if (!uncore_.write32(engine_base + kInstpm, (bits << 16) | bits)) [[unlikely]] return MemStatus::NoWake;
  const MemStatus st = wait_clear(engine_base + kInstpm, kInstpmSyncFlush, false);
  if (st == MemStatus::Timeout) return MemStatus::Timeout;   // (2 ms in all: the busy part is inside it)
  return st;
}

bool IntelMemTlb::ppgtt_register(EngineInstance e, uint32_t* offset, uint32_t* bit, bool* masked) const {
  const uint32_t v = uncore_.device().graphics_version;
  const uint32_t i = e.instance;
  *masked = false;
  *bit = 1u;
  if (v >= 800 && v < 1200) {
    switch (e.engine_class) {
      case EngineClass::Render: if (i != 0) return false; *offset = 0x4260; return true;
      case EngineClass::Video: if (i > 1) return false; *offset = i == 0 ? 0x4264 : 0x4268; return true;
      case EngineClass::Copy: if (i != 0) return false; *offset = 0x426c; return true;
      case EngineClass::VideoEnhance: if (i > 31) return false; *offset = 0x4270; *bit = 1u << i; return true;
      default: return false;
    }
  }
  const bool media_gt = uncore_.media_gt();
  const bool xelp = v >= 1200 && v < 1250;
  const bool xehp = (v >= 1255 && v <= 1274) || (media_gt && uncore_.device().media_version == 1300);
  if (!xelp && !xehp) return false;
  if (i > 15) return false;
  *bit = 1u << i;
  switch (e.engine_class) {
    case EngineClass::Render: if (media_gt) return false; *offset = 0xced8; return true;
    case EngineClass::Video: *offset = 0xcedc; *masked = true; return true;
    case EngineClass::VideoEnhance: *offset = 0xcee0; *masked = true; return true;
    case EngineClass::Copy: if (media_gt) return false; *offset = 0xcee4; return true;
    case EngineClass::Compute: if (media_gt) return false; *offset = 0xcf04; *masked = true; return true;
    case EngineClass::Other:   // the GSC of the Meteor Lake media GT: 0xcf04 bit 1
      if (!media_gt) return false;
      *offset = 0xcf04;
      *bit = 1u << 1;
      *masked = true;
      return true;
  }
  return false;
}

MemStatus IntelMemTlb::invalidate_ppgtt(ArrayView<const EngineInstance> awake) {
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  const bool media_gt = uncore_.media_gt();
  if (v < 800 || (v >= 1250 && v < 1255) || (v > 1274 && !(media_gt && d.media_version == 1300))) [[unlikely]] return MemStatus::Unsupported;
  // 12.55 to 12.74: multicast registers on the primary GT; plain registers on the Meteor Lake media GT.
  const bool multicast = v >= 1255 && !media_gt;
  if (multicast && !mcr_) [[unlikely]] return MemStatus::NotReady;
  struct Pending { uint32_t offset, bit; };
  Pending pending[24];
  uint32_t count = 0;
  for (const EngineInstance& e : awake) {
    uint32_t offset = 0, bit = 0;
    bool masked = false;
    if (!ppgtt_register(e, &offset, &bit, &masked)) [[unlikely]] return MemStatus::BadArgument;
    if (count == sizeof(pending) / sizeof(pending[0])) [[unlikely]] return MemStatus::BadArgument;
    pending[count++] = {offset, bit};
  }
  const bool oa = d.platform == Platform::TigerLake || d.platform == Platform::Dg1 || d.platform == Platform::RocketLake || d.platform == Platform::AlderLake;
  // Every domain held for the whole operation.
  IntelMemForcewake& fw = uncore_.forcewake();
  const DomainMask all = fw.domains();
  if (all != 0 && fw.get(all) != ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  MemStatus st = MemStatus::Ok;
  for (uint32_t k = 0; k < count && st == MemStatus::Ok; ++k) {
    uint32_t offset = 0, bit = 0;
    bool masked = false;
    (void)ppgtt_register(awake[k], &offset, &bit, &masked);
    st = write(offset, masked ? (bit << 16) | bit : bit, multicast);
  }
  if (st == MemStatus::Ok && oa) st = write(kGen12OaTlbInv, 1, false);
  for (uint32_t k = 0; k < count && st == MemStatus::Ok; ++k) st = wait_clear(pending[k].offset, pending[k].bit, multicast);
  if (st == MemStatus::Ok && oa) st = wait_clear(kGen12OaTlbInv, 1, false);
  if (all != 0) fw.put(all);
  return st;
}

}  // namespace hardware::intel_mem
