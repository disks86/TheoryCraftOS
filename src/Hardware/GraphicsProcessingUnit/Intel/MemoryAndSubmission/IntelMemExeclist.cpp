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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }
constexpr uint32_t kStopRing = 1u << 8;
constexpr uint32_t kGen8ExeclistEnable = 1u << 15;    // RING_MODE, gen 8 to 10
constexpr uint32_t kGen11DisableLegacy = 1u << 3;     // RING_MODE, gen 11 and later
constexpr uint32_t kXeMsixEnable = 1u << 13;          // RING_MODE, xe with MSI-X
constexpr uint32_t kRcuComputeEnable = 1u << 0;       // RCU_MODE, 12.55 and later
constexpr uint32_t kControlLoad = 1u << 0, kControlPreemptToIdle = 1u << 1;   // EXECLIST_CONTROL

}  // namespace

// ---------------------------------------------------------------- descriptor

MemStatus encode_descriptor(const IntelMemDevice& device, const DescriptorFields& f, uint64_t* descriptor) {
  const uint32_t v = device.graphics_version;
  if (v < 800) [[unlikely]] return MemStatus::Unsupported;
  if (f.context == 0 || (f.context & 0xFFF) != 0 || f.context >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (f.l3_llc_coherent && v != 800) [[unlikely]] return MemStatus::BadArgument;
  uint64_t d = kDescriptorValid | f.context;
  d |= f.force_pd_restore ? kDescriptorForcePdRestore : 0u;
  d |= f.force_restore ? kDescriptorForceRestore : 0u;
  d |= uint64_t{f.legacy_32bit ? 1u : 3u} << 3;
  d |= f.l3_llc_coherent ? (1u << 5) : 0u;
  d |= f.privileged ? (1u << 8) : 0u;
  if (v >= 1200) {
    if (f.priority > 2) [[unlikely]] return MemStatus::BadArgument;
    d |= uint64_t{f.priority} << 9;
  }
  if (v < 1100) {
    if (f.software_id >= (1u << 21)) [[unlikely]] return MemStatus::BadArgument;
    d |= uint64_t{f.software_id} << 32;
  } else if (v < 1250) {
    if (f.software_id > 0x7FF || (v >= 1200 && f.software_id == 0x7FF)) [[unlikely]] return MemStatus::BadArgument;   // 0x7ff: idle (gen 12)
    if (f.engine_instance >= 64 || static_cast<uint32_t>(f.engine_class) > 7) [[unlikely]] return MemStatus::BadArgument;
    d |= uint64_t{f.software_id} << 37;
    d |= uint64_t{f.engine_instance} << 48;
    d |= uint64_t{static_cast<uint32_t>(f.engine_class)} << 61;
  } else {
    if (f.software_id >= 0xFFFF || f.software_counter >= 64) [[unlikely]] return MemStatus::BadArgument;   // 0xffff: invalid/idle
    d |= uint64_t{f.software_id} << 39;
    d |= uint64_t{f.software_counter} << 58;
  }
  *descriptor = d;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- EXECLIST_STATUS

ExeclistStatus decode_execlist_status(const IntelMemDevice& device, uint32_t low, uint32_t high) {
  ExeclistStatus s;
  s.context_id = high;
  if (device.graphics_version >= 1100) {
    s.queue_invalid = (low & (1u << 0)) != 0;
    s.two_loads_pending = (low & (1u << 1)) != 0;
    s.preempt_to_idle_pending = (low & (1u << 2)) != 0;
    s.queue_valid = (low & (3u << 3)) != 0;
    s.context_active = (low & (1u << 7)) != 0;
    s.active_element = static_cast<uint8_t>((low >> 8) & 0xF);
    s.switch_reason = (low >> 12) & 0x7FFF;
    s.arbitration_enabled = (low & (1u << 27)) != 0;
    s.load_pending = (low & (1u << 30)) != 0;
  } else {
    s.current_pointer = static_cast<uint8_t>(low & 1);
    s.write_pointer = static_cast<uint8_t>((low >> 1) & 1);
    s.queue_full = (low & (1u << 2)) != 0;
    s.element1_valid = (low & (1u << 3)) != 0;
    s.element0_valid = (low & (1u << 4)) != 0;
    s.switch_reason = (low >> 5) & 0x1FF;
    s.active_status = static_cast<uint8_t>((low >> 14) & 3);
    s.arbitration_enabled = (low & (1u << 16)) != 0;
    s.element1_active = (low & (1u << 17)) != 0;
    s.element0_active = (low & (1u << 18)) != 0;
  }
  return s;
}

// ---------------------------------------------------------------- engine

IntelMemExeclistEngine::IntelMemExeclistEngine(IntelMemUncore& uncore, const ExeclistConfig& config)
    : uncore_(uncore), device_(uncore.device()), config_(config) {
  engine_present_ = device_.graphics_version >= 800 && engine_base(device_, config.engine_class, config.instance, &base_);
  gen11_ = device_.graphics_version >= 1100;
  entries_ = gen11_ ? 12 : 6;
  csb_mmio_ = gen11_ ? 0x3C0 : 0x370;
}

void IntelMemExeclistEngine::write_page(uint32_t dword, uint32_t value) {
  ArrayView<uint32_t> slot = config_.status_page.subview(dword, 1);
  __atomic_store_n(&slot[0], value, __ATOMIC_RELEASE);
  if (config_.clean_status_page) driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(slot)));
}

MemStatus IntelMemExeclistEngine::start(uint32_t* esr) {
  if (!engine_present_) [[unlikely]] return MemStatus::Unsupported;
  if (config_.status_page.size() < 1024 || (config_.status_page_ggtt & 0xFFF) != 0 || config_.status_page_ggtt >= k4G) [[unlikely]]
    return MemStatus::BadArgument;
  IntelMemWellHold hold(uncore_.forcewake());
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  bool ok = true;
  auto wr = [&](uint32_t offset, uint32_t value) { ok = uncore_.write32(base_ + offset, value) && ok; };
  const uint32_t v = device_.graphics_version;
  const uint32_t page = static_cast<uint32_t>(config_.status_page_ggtt);

  wr(reg::kRingHwstamEngine, 0xFFFFFFFFu);
  if (config_.flavour == DriverFlavour::Xe) {
    wr(reg::kRingModeGen7Engine, masked_set(kGen11DisableLegacy));
    wr(reg::kRingHwsPgaEngine, page);
    if (v >= 1255) ok = uncore_.write32(reg::kGen12RcuMode, masked_set(kRcuComputeEnable)) && ok;
    if (config_.msix) wr(reg::kRingModeGen7Engine, masked_set(kXeMsixEnable));
    uint32_t readback = 0;
    ok = uncore_.read32(base_ + reg::kRingHwsPgaEngine, &readback) && ok;
    if (!ok) [[unlikely]] return MemStatus::NoWake;
    if (readback == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (esr) *esr = 0;
  } else {
    wr(reg::kRingModeGen7Engine, masked_set(v < 1100 ? kGen8ExeclistEnable : kGen11DisableLegacy));
    wr(reg::kRingMiModeEngine, masked_clear(kStopRing));
    wr(reg::kRingHwsPgaEngine, page);
    uint32_t readback = 0;
    ok = uncore_.read32(base_ + reg::kRingHwsPgaEngine, &readback) && ok;   // posting read
    if (!ok) [[unlikely]] return MemStatus::NoWake;
    if (readback == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    wr(reg::kRingEmrEngine, 0xFFFFFFFFu);
    wr(reg::kRingEirEngine, 0xFFFFFFFFu);
    uint32_t status = 0;
    ok = uncore_.read32(base_ + reg::kRingEsrEngine, &status) && ok;
    if (esr) *esr = status;
    wr(reg::kRingEmrEngine, ~1u);   // only the instruction error raises the engine's error interrupt
    if (!ok) [[unlikely]] return MemStatus::NoWake;
  }
  kernel::ScopedMutex lock(mutex_);
  return reset_csb_locked();
}

MemStatus IntelMemExeclistEngine::reset_csb() {
  if (!engine_present_) [[unlikely]] return MemStatus::Unsupported;
  if (config_.status_page.size() < 1024) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  return reset_csb_locked();
}

MemStatus IntelMemExeclistEngine::reset_csb_locked() {
  const uint32_t last = entries_ - 1;
  const uint32_t pointers = 0xFFFF0000u | (last << 8) | last;
  if (!uncore_.write32(base_ + reg::kRingContextStatusPtrEngine, pointers)) [[unlikely]] return MemStatus::NoWake;
  csb_head_ = last;
  ArrayView<uint32_t> csb = config_.status_page.subview(kCsbStatusPageDword, 2 * entries_);
  for (uint32_t& d : csb) __atomic_store_n(&d, 0xFFFFFFFFu, __ATOMIC_RELAXED);
  __atomic_store_n(&config_.status_page[csb_write_pointer_dword()], last, __ATOMIC_RELEASE);
  if (config_.clean_status_page) {
    driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(csb)));
    driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(config_.status_page.subview(csb_write_pointer_dword(), 1))));
  }
  if (!uncore_.write32(base_ + reg::kRingContextStatusPtrEngine, pointers)) [[unlikely]] return MemStatus::NoWake;
  inflight_[0] = inflight_[1] = Port();
  pending_[0] = pending_[1] = Port();
  active_ = 0;
  pending_valid_ = false;
  idle_pending_ = false;
  if (preempting_) {
    preempting_ = false;
    write_page(kPreemptDword, 0);
  }
  return MemStatus::Ok;
}

MemStatus IntelMemExeclistEngine::submit(ArrayView<const ExeclistElement> elements) {
  kernel::ScopedMutex lock(mutex_);
  return submit_locked(elements);
}

MemStatus IntelMemExeclistEngine::submit_locked(ArrayView<const ExeclistElement> elements) {
  if (!engine_present_) [[unlikely]] return MemStatus::Unsupported;
  if (elements.empty() || elements.size() > 2) [[unlikely]] return MemStatus::BadArgument;
  for (const ExeclistElement& e : elements)
    if ((e.descriptor & kDescriptorValid) == 0) [[unlikely]] return MemStatus::BadArgument;
  if (elements.size() == 2 && descriptor_context(elements[0].descriptor) == descriptor_context(elements[1].descriptor)) [[unlikely]]
    return MemStatus::BadArgument;   // the same context must not be in both elements
  if (pending_valid_ && descriptor_context(pending_[0].descriptor) != descriptor_context(elements[0].descriptor))
    return MemStatus::Busy;   // not acknowledged yet, and not a lite restore of the same context
  const uint64_t d0 = elements[0].descriptor;
  const uint64_t d1 = elements.size() == 2 ? elements[1].descriptor : 0;

  IntelMemWellHold hold(uncore_.forcewake());
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  bool ok = true;
  if (!gen11_) {
    const uint32_t port = base_ + reg::kRingElspEngine;   // element 1 high, low, element 0 high, low; the last write loads
    ok = uncore_.write32(port, static_cast<uint32_t>(d1 >> 32)) && ok;
    ok = uncore_.write32(port, static_cast<uint32_t>(d1)) && ok;
    ok = uncore_.write32(port, static_cast<uint32_t>(d0 >> 32)) && ok;
    ok = uncore_.write32(port, static_cast<uint32_t>(d0)) && ok;
  } else {
    const uint32_t queue = base_ + reg::kRingExeclistSqContentsEngine;
    ok = uncore_.write32(queue + 0, static_cast<uint32_t>(d0)) && ok;
    ok = uncore_.write32(queue + 4, static_cast<uint32_t>(d0 >> 32)) && ok;
    ok = uncore_.write32(queue + 8, static_cast<uint32_t>(d1)) && ok;
    ok = uncore_.write32(queue + 12, static_cast<uint32_t>(d1 >> 32)) && ok;
    ok = uncore_.write32(base_ + reg::kRingExeclistControlEngine, kControlLoad) && ok;
  }
  if (!ok) [[unlikely]] return MemStatus::NoWake;
  pending_[0] = Port{d0, elements[0].tag, true};
  pending_[1] = elements.size() == 2 ? Port{d1, elements[1].tag, true} : Port();
  pending_valid_ = true;
  return MemStatus::Ok;
}

MemStatus IntelMemExeclistEngine::preempt(ArrayView<const ExeclistElement> elements) {
  kernel::ScopedMutex lock(mutex_);
  if (config_.status_page.size() < 1024) [[unlikely]] return MemStatus::BadArgument;
  write_page(kPreemptDword, 1);
  const MemStatus st = submit_locked(elements);
  if (st != MemStatus::Ok) [[unlikely]] {
    write_page(kPreemptDword, preempting_ ? 1u : 0u);
    return st;
  }
  preempting_ = true;
  return MemStatus::Ok;
}

bool IntelMemExeclistEngine::preempt_flag() const {
  kernel::ScopedMutex lock(mutex_);
  return config_.status_page.size() > kPreemptDword && __atomic_load_n(&config_.status_page[kPreemptDword], __ATOMIC_ACQUIRE) != 0;
}

MemStatus IntelMemExeclistEngine::preempt_to_idle() {
  if (!engine_present_) [[unlikely]] return MemStatus::Unsupported;
  if (!gen11_) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  if (pending_valid_) return MemStatus::Busy;
  if (!uncore_.write32(base_ + reg::kRingExeclistControlEngine, kControlPreemptToIdle)) [[unlikely]] return MemStatus::NoWake;
  idle_pending_ = true;
  return MemStatus::Ok;
}

bool IntelMemExeclistEngine::read_entry(uint32_t index, uint32_t* low, uint32_t* high) {
  const uint32_t at = kCsbStatusPageDword + 2 * index;
  ArrayView<uint32_t> entry = config_.status_page.subview(at, 2);
  auto load = [&] {
    if (config_.clean_status_page) driver::dma_invalidate(words_as_bytes(ArrayView<const uint32_t>(entry)));
    *low = __atomic_load_n(&entry[0], __ATOMIC_ACQUIRE);
    *high = __atomic_load_n(&entry[1], __ATOMIC_ACQUIRE);
    return !(*low == 0xFFFFFFFFu && *high == 0xFFFFFFFFu);
  };
  bool good = load();
  if (!good) {
    // A torn read: the hardware has not finished writing the entry. Re-read for 10 us, then take the MMIO copy.
    good = driver::IRegisterSpace::poll(uncore_.time(), kTornReadUs, 1, load);
    if (!good) {
      __atomic_fetch_add(&torn_reads_, 1, __ATOMIC_RELAXED);
      const uint32_t mmio = base_ + csb_mmio_ + 8 * index;
      if (!uncore_.read32(mmio, low) || !uncore_.read32(mmio + 4, high)) [[unlikely]] return false;
    }
  }
  // Mark the entry consumed, so that the next pass recognises it as not yet rewritten.
  __atomic_store_n(&entry[0], 0xFFFFFFFFu, __ATOMIC_RELAXED);
  __atomic_store_n(&entry[1], 0xFFFFFFFFu, __ATOMIC_RELEASE);
  if (config_.clean_status_page) driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(entry)));
  return true;
}

void IntelMemExeclistEngine::push(ArrayView<ExeclistEvent> events, uint32_t* count, ExeclistEventKind kind, const Port& port, bool completed) {
  if (*count >= events.size()) [[unlikely]] return;
  events[(*count)++] = ExeclistEvent{kind, completed, port.tag, port.descriptor};
}

void IntelMemExeclistEngine::promote(bool completed_running, ArrayView<ExeclistEvent> events, uint32_t* count) {
  if (!pending_valid_ && !idle_pending_) [[unlikely]] {
    __atomic_fetch_add(&unexpected_waits_, 1, __ATOMIC_RELAXED);   // a promotion with nothing submitted: nothing to do
    return;
  }
  for (uint32_t i = active_; i < 2; ++i) {
    const Port& p = inflight_[i];
    if (!p.valid) continue;
    bool continues = false;   // a lite restore: the same context stays on the hardware
    for (const Port& next : pending_)
      continues = continues || (pending_valid_ && next.valid && descriptor_context(next.descriptor) == descriptor_context(p.descriptor));
    if (!continues) push(events, count, ExeclistEventKind::SwitchedOut, p, i == active_ && completed_running);
  }
  if (pending_valid_) {
    inflight_[0] = pending_[0];
    inflight_[1] = pending_[1];
    push(events, count, ExeclistEventKind::Promoted, inflight_[0], false);
  } else {
    inflight_[0] = inflight_[1] = Port();   // preempt to idle
    push(events, count, ExeclistEventKind::Idle, Port(), false);
  }
  active_ = 0;
  pending_[0] = pending_[1] = Port();
  pending_valid_ = false;
  idle_pending_ = false;
  if (preempting_) {
    preempting_ = false;
    write_page(kPreemptDword, 0);
  }
}

void IntelMemExeclistEngine::advance(bool completed, ArrayView<ExeclistEvent> events, uint32_t* count) {
  if (active_ >= 2 || !inflight_[active_].valid) [[unlikely]] {
    __atomic_fetch_add(&unexpected_waits_, 1, __ATOMIC_RELAXED);   // an element finished that was never promoted
    return;
  }
  push(events, count, ExeclistEventKind::SwitchedOut, inflight_[active_], completed);
  inflight_[active_] = Port();
  ++active_;
  if (active_ >= 2 || !inflight_[active_].valid) {
    inflight_[0] = inflight_[1] = Port();
    active_ = 0;
    if (!pending_valid_) push(events, count, ExeclistEventKind::Idle, Port(), false);
  }
}

void IntelMemExeclistEngine::consume(uint32_t low, uint32_t high, ArrayView<ExeclistEvent> events, uint32_t* count) {
  const uint32_t v = device_.graphics_version;
  if (v < 1200) {
    // Gen 8 to 11: bit 0 idle to active, bit 1 preempted promote the pending submission; anything else finishes the running element.
    const bool promoted = (low & 3u) != 0;
    const bool complete = (low & (1u << 4)) != 0;
    if (promoted) promote(complete, events, count);
    else advance(true, events, count);
    return;
  }
  bool new_queue = false, away_none = false;
  uint32_t detail = 0;
  if (v < 1250) {
    new_queue = (low & 1u) != 0;
    away_none = ((high >> 15) & 0x7FF) == 0x7FF;
    detail = high & 0xF;
  } else {
    new_queue = (high & 2u) != 0;
    away_none = (high >> 10) == 0xFFFF;   // bits 31:10 read as one field (i915)
    detail = low & 0xF;
  }
  if (new_queue || away_none) {
    promote(!away_none && detail == 0, events, count);
    return;
  }
  if (detail != 0) __atomic_fetch_add(&unexpected_waits_, 1, __ATOMIC_RELAXED);   // the driver polls semaphores: a wait event is not expected
  advance(detail == 0, events, count);
}

MemStatus IntelMemExeclistEngine::process_csb(ArrayView<ExeclistEvent> events, uint32_t* count) {
  *count = 0;
  if (!engine_present_) [[unlikely]] return MemStatus::Unsupported;
  if (config_.status_page.size() < 1024) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  ArrayView<uint32_t> pointer = config_.status_page.subview(csb_write_pointer_dword(), 1);
  if (config_.clean_status_page) driver::dma_invalidate(words_as_bytes(ArrayView<const uint32_t>(pointer)));
  const uint32_t write = __atomic_load_n(&pointer[0], __ATOMIC_ACQUIRE);
  if (write >= entries_) [[unlikely]] return MemStatus::Invalid;
  while (csb_head_ != write) {
    csb_head_ = (csb_head_ + 1) % entries_;
    uint32_t low = 0, high = 0;
    if (!read_entry(csb_head_, &low, &high)) [[unlikely]] return MemStatus::NoWake;
    consume(low, high, events, count);
  }
  return MemStatus::Ok;
}

MemStatus IntelMemExeclistEngine::status(ExeclistStatus* out) {
  if (!engine_present_) [[unlikely]] return MemStatus::Unsupported;
  uint32_t low = 0, high = 0;
  if (!uncore_.read32(base_ + reg::kRingExeclistStatusLoEngine, &low) || !uncore_.read32(base_ + reg::kRingExeclistStatusLoEngine + 4, &high)) [[unlikely]]
    return MemStatus::NoWake;
  if (low == 0xFFFFFFFFu && high == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  *out = decode_execlist_status(device_, low, high);
  return MemStatus::Ok;
}

uint32_t IntelMemExeclistEngine::inflight(ArrayView<ExeclistElement> out) const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (uint32_t i = active_; i < 2 && n < out.size(); ++i)
    if (inflight_[i].valid) out[n++] = ExeclistElement{inflight_[i].descriptor, inflight_[i].tag};
  return n;
}

bool IntelMemExeclistEngine::pending() const {
  kernel::ScopedMutex lock(mutex_);
  return pending_valid_;
}

// ---------------------------------------------------------------- timeslicing

void IntelMemTimeslicer::update(uint32_t count, uint64_t now_us) {
  if (count >= 2) {
    if (!armed_) deadline_ = now_us + slice_us_;
    armed_ = true;
  } else {
    armed_ = false;
  }
}

void IntelMemTimeslicer::switched(uint64_t now_us) {
  if (armed_) deadline_ = now_us + slice_us_;
}

void IntelMemTimeslicer::rotate(ArrayView<ExeclistElement> queue) {
  if (queue.size() < 2) return;
  const ExeclistElement first = queue[0];
  for (uint64_t i = 1; i < queue.size(); ++i) queue[i - 1] = queue[i];
  queue[queue.size() - 1] = first;
}

}  // namespace hardware::intel_mem
