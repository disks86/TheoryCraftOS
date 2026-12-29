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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {

using intel_mem::EngineClass;
using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

intel_mem::InterruptConfig interrupt_config(const IclTopology& topology) {
  intel_mem::InterruptConfig c;
  c.engines = engine_set(topology);
  c.execlists = true;
  c.pm_events = 0;   // 14.2 step 4: frequency events are enabled on demand (15.2)
  return c;
}

// 14.2 step 4: IMR all-ones, IER 0, IIR all-ones twice (a second event may have been latched behind the first).
void reset_quadruple(intel_mem::IntelMemUncore& u, uint32_t imr, uint32_t ier, uint32_t iir) {
  u.raw_write32(imr, kAllOnes);
  u.raw_write32(ier, 0);
  u.raw_write32(iir, kAllOnes);
  u.raw_write32(iir, kAllOnes);
}
}  // namespace

bool IclInterruptEvents::any() const {
  for (uint16_t e : engine) {
    if (e != 0) return true;
  }
  return guc != 0 || pm != 0 || gu_misc != 0 || pcu != 0 || display;
}

bool engine_of(EngineClass engine_class, uint32_t instance, IclEngine* out) {
  switch (engine_class) {
    case EngineClass::Render: if (instance != 0) return false; *out = IclEngine::Rcs0; return true;
    case EngineClass::Copy: if (instance != 0) return false; *out = IclEngine::Bcs0; return true;
    case EngineClass::VideoEnhance: if (instance != 0) return false; *out = IclEngine::Vecs0; return true;
    case EngineClass::Video:
      if (instance == 0) { *out = IclEngine::Vcs0; return true; }
      if (instance == 2) { *out = IclEngine::Vcs2; return true; }
      return false;
    default: return false;
  }
}

intel_mem::EngineSet engine_set(const IclTopology& topology) {
  intel_mem::EngineSet s;
  s.render = topology.has(IclEngine::Rcs0) ? 1 : 0;
  s.copy = topology.has(IclEngine::Bcs0) ? 1 : 0;
  s.video = topology.vdbox_mask;
  s.video_enhance = topology.vebox_mask;
  return s;
}

IntelIclInterrupts::IntelIclInterrupts(intel_mem::IntelMemUncore& uncore, const IclTopology& topology)
    : uncore_(uncore), topology_(topology), gt_(uncore, interrupt_config(topology)) {}

MemStatus IntelIclInterrupts::reset() {
  // Steps 1 and 2 (and the drain of stale identities) are intel_mem's.
  const MemStatus s = gt_.reset();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 3: PMINTRMSK sits in the GT well (0x9600-0xAFFF).
  if (!uncore_.write32(kPmIntrMsk, kAllOnes)) [[unlikely]] return MemStatus::NoWake;
  // Step 4. The display engine's own quadruples are the display unit's (12.8); here its master control is switched off, unless the
  // display unit runs (then DISPLAY_INT_CTL and GU_MISC are its own: its reset and postinstall write them).
  if (!display_owned()) {
    uncore_.raw_write32(kDisplayIntCtl, 0);
    reset_quadruple(uncore_, kGuMiscImr, kGuMiscIer, kGuMiscIir);
  }
  reset_quadruple(uncore_, kPcuImr, kPcuIer, kPcuIir);
  __atomic_store_n(&pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&dead_, false, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

MemStatus IntelIclInterrupts::enable(bool opregion) {
  // Step 6 first, so that the master enable (written by intel_mem last, step 7) comes after everything.
  if (opregion && !display_owned()) {
    uncore_.raw_write32(kGuMiscIer, kGuMiscGse);
    uncore_.raw_write32(kGuMiscImr, ~kGuMiscGse);
  }
  // Step 3: engine interrupts stay unmasked permanently (masking on demand needs forcewake and keeps the GT out of RC6). intel_mem
  // unmasks an engine's user interrupt in RING_IMR while it has a waiter: every present engine gets one for good.
  if (!waiters_added_) {
    for (uint32_t i = 0; i < kIclEngineCount; ++i) {
      const IclEngine engine = static_cast<IclEngine>(i);
      if (!topology_.has(engine)) continue;
      const IclEngineInfo& info = engine_info(engine);
      const MemStatus w = gt_.add_waiter(info.engine_class, info.instance);
      if (w != MemStatus::Ok) [[unlikely]] return w;
    }
    waiters_added_ = true;
  }
  // Steps 1 to 5 and 7.
  return gt_.enable();
}

bool IntelIclInterrupts::on_interrupt() {
  uint32_t master = 0;
  const bool gt_pending = gt_.fast_check(&master, false);
  if (master == kAllOnes) [[unlikely]] {               // the device does not answer: not ours, master left alone
    __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
    return false;
  }
  if (!gt_pending && (master & kMasterSources) == 0) {
    gt_.enable_master();                               // 14.3 step 1: not ours
    return false;
  }
  __atomic_fetch_or(&pending_, master & kMasterSources, __ATOMIC_ACQ_REL);
  return true;
}

MemStatus IntelIclInterrupts::service(IclInterruptEvents* out) {
  *out = IclInterruptEvents{};
  const uint32_t master = __atomic_exchange_n(&pending_, 0u, __ATOMIC_ACQ_REL);
  if (master & (kMasterDw0 | kMasterDw1)) {
    intel_mem::InterruptReport report;
    const MemStatus s = gt_.service(master, &report, false);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    out->lost = report.lost_identities + report.dropped;
    for (uint32_t k = 0; k < report.engine_count; ++k) {
      const intel_mem::EngineEvent& e = report.engines[k];
      IclEngine engine;
      if (!engine_of(e.engine_class, e.instance, &engine) || !topology_.has(engine)) [[unlikely]] {
        ++out->lost;
        continue;
      }
      out->engine[static_cast<uint32_t>(engine)] |= e.events;
    }
    for (uint32_t k = 0; k < report.other_count; ++k) {
      const intel_mem::OtherEvent& o = report.others[k];
      if (o.source == static_cast<uint8_t>(intel_mem::OtherSource::Guc)) out->guc |= o.events;
      else ++out->lost;   // (KCR and the other class 4 sources are never enabled by this unit)
    }
    out->pm = report.pm_events;
  }
  const bool display_owned = this->display_owned();
  if ((master & kMasterGuMisc) && !display_owned) {
    const uint32_t iir = uncore_.raw_read32(kGuMiscIir);
    if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (iir != 0) uncore_.raw_write32(kGuMiscIir, iir);
    out->gu_misc = iir;
  }
  if (master & kMasterPcu) {
    const uint32_t iir = uncore_.raw_read32(kPcuIir);
    if (iir == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (iir != 0) uncore_.raw_write32(kPcuIir, iir);
    out->pcu = iir;
  }
  // GU_MISC of a running display unit is read by its own routine (the OpRegion event, 12.8).
  out->display = (master & (display_owned ? (kMasterDisplay | kMasterGuMisc) : kMasterDisplay)) != 0;
  return MemStatus::Ok;
}

void IntelIclInterrupts::defer(uint32_t master) {
  if (master == kAllOnes) [[unlikely]] return;
  const uint32_t gt = master & (kMasterDw0 | kMasterDw1 | kMasterPcu);
  if (gt != 0) __atomic_fetch_or(&pending_, gt, __ATOMIC_ACQ_REL);
}

void IntelIclInterrupts::finish() { gt_.enable_master(); }

MemStatus IntelIclInterrupts::poll(IclInterruptEvents* events) {
  *events = IclInterruptEvents{};
  if (!on_interrupt()) return __atomic_load_n(&dead_, __ATOMIC_ACQUIRE) ? MemStatus::Dead : MemStatus::Ok;
  const MemStatus s = service(events);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  finish();
  return MemStatus::Ok;
}

}  // namespace hardware::intel_icl
