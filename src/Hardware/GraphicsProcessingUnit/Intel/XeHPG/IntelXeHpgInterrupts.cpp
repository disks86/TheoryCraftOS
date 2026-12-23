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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

void add_list(const XeHpgEngineList& list, intel_mem::EngineSet* set) {
  using intel_mem::EngineClass;
  for (const XeHpgEngine& e : list.view()) {
    const uint16_t bit = static_cast<uint16_t>(1u << e.instance);
    switch (e.engine_class) {
      case EngineClass::Render: set->render |= bit; break;
      case EngineClass::Video: set->video |= bit; break;
      case EngineClass::VideoEnhance: set->video_enhance |= bit; break;
      case EngineClass::Copy: set->copy |= bit; break;
      case EngineClass::Compute: set->compute |= bit; break;
      case EngineClass::Other: set->gsc = set->gsc || e.instance == kGscInstance; break;
    }
  }
}

intel_mem::InterruptConfig config_of(const XeHpgEngineList& primary, const XeHpgEngineList* media, intel_mem::IntelMemUncore* media_uncore,
                                     const XeHpgInterruptOptions& options) {
  intel_mem::InterruptConfig config;
  config.engines = IntelXeHpgInterrupts::engine_set(primary, media);
  config.execlists = options.execlists;
  config.pm_events = options.pm_events;
  config.media_uncore = media ? media_uncore : nullptr;
  return config;
}

}  // namespace

XeHpgStatus handle_hardware_errors(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, uint32_t master, XeHpgHardwareErrors* out) {
  *out = XeHpgHardwareErrors{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!facts(identity.family()).hardware_errors) return XeHpgStatus::Ok;   // the integrated parts do not use bits 26 to 28
  for (uint32_t severity = 0; severity < 3; ++severity) {
    if ((master & (1u << (irq::kMasterErrorShift + severity))) == 0) continue;
    out->reported = static_cast<uint8_t>(out->reported | (1u << severity));
    const uint32_t reg = irq::kDevErrStat[severity];
    const uint32_t value = bar0.read32(reg);
    if (value == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
    if (value == 0) {
      out->blank = static_cast<uint8_t>(out->blank | (1u << severity));   // "the source register was blank"
      continue;
    }
    out->source[severity] = value;
    out->csc_failed = out->csc_failed || (value & irq::kErrorCsc) != 0;
    bar0.write32(reg, value);   // written back to clear it
  }
  if (out->csc_failed) [[unlikely]] return XeHpgStatus::FirmwareFailed;
  return XeHpgStatus::Ok;
}

intel_mem::EngineSet IntelXeHpgInterrupts::engine_set(const XeHpgEngineList& primary, const XeHpgEngineList* media) {
  intel_mem::EngineSet set;
  add_list(primary, &set);
  if (media) add_list(*media, &set);
  return set;
}

IntelXeHpgInterrupts::IntelXeHpgInterrupts(const XeHpgIdentity& identity, const XeHpgEngineList& primary, const XeHpgEngineList* media,
                                           intel_mem::IntelMemUncore& primary_uncore, intel_mem::IntelMemUncore* media_uncore,
                                           const XeHpgInterruptOptions& options)
    : identity_(identity),
      uncore_(primary_uncore),
      media_ok_(media == nullptr || media_uncore != nullptr),
      options_(options),
      engines_(primary_uncore, config_of(primary, media, media_uncore, options)) {}

XeHpgStatus IntelXeHpgInterrupts::clear_block(uint32_t base) {
  // IMR all-ones, IER 0, IIR cleared twice (an event latched while the first write ran is caught by the second).
  if (uncore_.raw_read32(base + irq::kImr) == kAllOnes && uncore_.raw_read32(base + irq::kIer) == kAllOnes) [[unlikely]] {
    return XeHpgStatus::Dead;
  }
  uncore_.raw_write32(base + irq::kImr, kAllOnes);
  uncore_.raw_write32(base + irq::kIer, 0);
  uncore_.raw_write32(base + irq::kIir, kAllOnes);
  uncore_.raw_write32(base + irq::kIir, kAllOnes);
  return XeHpgStatus::Ok;
}

void IntelXeHpgInterrupts::count_errors(const XeHpgHardwareErrors& errors) {
  for (uint32_t severity = 0; severity < 3; ++severity) {
    if ((errors.reported >> severity) & 1u) __atomic_add_fetch(&errors_[severity], 1u, __ATOMIC_RELAXED);
  }
  if (errors.csc_failed) [[unlikely]] __atomic_store_n(&firmware_failed_, true, __ATOMIC_RELEASE);
}

uint32_t IntelXeHpgInterrupts::error_count(ErrorSeverity severity) const {
  const uint32_t index = static_cast<uint32_t>(severity);
  return index < 3 ? __atomic_load_n(&errors_[index], __ATOMIC_RELAXED) : 0;
}

XeHpgStatus IntelXeHpgInterrupts::reset(XeHpgHardwareErrors* latched) {
  if (latched) *latched = XeHpgHardwareErrors{};
  if (!identity_.valid() || !media_ok_) [[unlikely]] return XeHpgStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  reset_done_ = false;
  if (uncore_.raw_read32(irq::kTileMaster) == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
  uncore_.raw_write32(irq::kTileMaster, 0);
  XeHpgStatus s = from_mem_status(engines_.reset());
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = clear_block(irq::kPcuIrq)) != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = clear_block(irq::kGuMiscIrq)) != XeHpgStatus::Ok) [[unlikely]] return s;
  guc_events_[0] = guc_events_[1] = 0;
  // 14.3: errors latched before the driver loaded; then GFX_MSTR_IRQ written back, the last register of the reset (a lower-level source
  // cleared after it could latch its bit again).
  const uint32_t master = uncore_.raw_read32(irq::kMasterControl);
  if (master == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
  XeHpgHardwareErrors errors;
  s = handle_hardware_errors(identity_, uncore_.bar0(), master, &errors);
  count_errors(errors);
  if (latched) *latched = errors;
  uncore_.raw_write32(irq::kMasterControl, master);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  reset_done_ = true;
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgInterrupts::write_guc_locked(GtKind gt, uint16_t events) {
  const uint32_t index = gt == GtKind::Media ? 1u : 0u;
  // All-ones is the reset value of the mask; the enable register (bits 15:0 always 0) tells a dead device apart.
  if (uncore_.raw_read32(irq::kGucEnable) == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
  guc_events_[index] = events;
  // One enable field (bits 31:16) for both GuCs: the union of what each wants.
  uncore_.raw_write32(irq::kGucEnable, uint32_t{static_cast<uint16_t>(guc_events_[0] | guc_events_[1])} << 16);
  const uint32_t mask = uncore_.raw_read32(irq::kGucMask);
  const uint32_t shift = index ? 0u : 16u;
  const uint32_t value = (mask & ~(0xFFFFu << shift)) | (uint32_t{static_cast<uint16_t>(~events)} << shift);
  uncore_.raw_write32(irq::kGucMask, value);
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgInterrupts::set_guc_events(GtKind gt, uint16_t events) {
  if (gt == GtKind::Media && !facts(identity_.family()).media_gt) [[unlikely]] return XeHpgStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  if (!reset_done_) [[unlikely]] return XeHpgStatus::NotReady;
  return write_guc_locked(gt, events);
}

XeHpgStatus IntelXeHpgInterrupts::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (firmware_failed()) [[unlikely]] return XeHpgStatus::FirmwareFailed;
  if (!reset_done_) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgStatus s = from_mem_status(engines_.enable());
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (options_.guc && (s = write_guc_locked(GtKind::Primary, irq::kGucToHost)) != XeHpgStatus::Ok) [[unlikely]] return s;
  if (options_.media_guc && facts(identity_.family()).media_gt &&
      (s = write_guc_locked(GtKind::Media, irq::kGucToHost)) != XeHpgStatus::Ok) [[unlikely]] {
    return s;
  }
  if (options_.opregion) {
    const uint32_t imr = uncore_.raw_read32(irq::kGuMiscIrq + irq::kImr);
    const uint32_t ier = uncore_.raw_read32(irq::kGuMiscIrq + irq::kIer);
    if (imr == kAllOnes && ier == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
    uncore_.raw_write32(irq::kGuMiscIrq + irq::kIer, ier | irq::kGuMiscGse);
    uncore_.raw_write32(irq::kGuMiscIrq + irq::kImr, imr & ~irq::kGuMiscGse);
  }
  uncore_.raw_write32(irq::kTileMaster, irq::kTileMasterEnable);   // step 5: last
  return XeHpgStatus::Ok;
}

IrqClaim IntelXeHpgInterrupts::top_half(uint32_t* master) {
  *master = 0;
  uncore_.raw_write32(irq::kTileMaster, 0);
  const uint32_t tile = uncore_.raw_read32(irq::kTileMaster);
  if (tile == kAllOnes) [[unlikely]] {
    *master = kAllOnes;
    return IrqClaim::Unreachable;
  }
  const uint32_t tiles = tile & irq::kTileBits;
  if (tiles == 0) {
    uncore_.raw_write32(irq::kTileMaster, irq::kTileMasterEnable);
    return IrqClaim::NotOurs;
  }
  uncore_.raw_write32(irq::kTileMaster, tiles);
  const uint32_t value = uncore_.raw_read32(irq::kMasterControl);
  *master = value;
  if (value == kAllOnes) [[unlikely]] return IrqClaim::Unreachable;
  uncore_.raw_write32(irq::kMasterControl, value);
  return IrqClaim::Pending;
}

XeHpgStatus IntelXeHpgInterrupts::service(uint32_t master, XeHpgInterruptReport* report) {
  *report = XeHpgInterruptReport{};
  report->master = master;
  if (master == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
  {
    // Steps 3a to 3c share the selector and identity registers: one lock over the banks (and the rest of the register work).
    kernel::ScopedMutex lock(mutex_);
    if (master & (irq::kMasterDw0 | irq::kMasterDw1)) {
      const XeHpgStatus s = from_mem_status(engines_.service(master & (irq::kMasterDw0 | irq::kMasterDw1), &report->gt, false));
      if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    }
    if (master & irq::kMasterErrors) {
      const XeHpgStatus s = handle_hardware_errors(identity_, uncore_.bar0(), master, &report->errors);
      count_errors(report->errors);
      if (s != XeHpgStatus::Ok) [[unlikely]] return s;   // Dead, or FirmwareFailed: the master stays off
    }
    if (master & irq::kMasterGuMisc) {
      const uint32_t iir = uncore_.raw_read32(irq::kGuMiscIrq + irq::kIir);
      if (iir == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
      if (iir != 0) uncore_.raw_write32(irq::kGuMiscIrq + irq::kIir, iir);
      report->gu_misc = iir;
    }
  }
  if (master & irq::kMasterDisplay) {
    // Run without the lock: the display handler may call back into this object (a waiter for a flip).
    if (options_.display) {
      options_.display->handle_display_interrupt();
      report->display_handled = true;
    } else {
      report->display = true;
    }
  }
  uncore_.raw_write32(irq::kTileMaster, irq::kTileMasterEnable);
  return XeHpgStatus::Ok;
}

XeHpgStatus IntelXeHpgInterrupts::add_waiter(intel_mem::EngineClass engine_class, uint32_t instance) {
  return from_mem_status(engines_.add_waiter(engine_class, instance));
}

XeHpgStatus IntelXeHpgInterrupts::remove_waiter(intel_mem::EngineClass engine_class, uint32_t instance) {
  return from_mem_status(engines_.remove_waiter(engine_class, instance));
}

}  // namespace hardware::intel_xehpg
