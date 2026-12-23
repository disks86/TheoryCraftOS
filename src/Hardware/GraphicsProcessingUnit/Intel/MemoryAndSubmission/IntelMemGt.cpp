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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemQuirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

MemStatus from_forcewake(ForcewakeStatus status) {
  switch (status) {
    case ForcewakeStatus::Ok: return MemStatus::Ok;
    case ForcewakeStatus::Timeout: return MemStatus::Timeout;
    case ForcewakeStatus::Dead: return MemStatus::Dead;
    case ForcewakeStatus::NoDomain: return MemStatus::Invalid;
  }
  return MemStatus::Invalid;
}

constexpr EngineClass kEngineClasses[] = {EngineClass::Render, EngineClass::Video, EngineClass::VideoEnhance, EngineClass::Copy,
                                          EngineClass::Compute};

}  // namespace

const char* gt_step_name(GtStep step) {
  switch (step) {
    case GtStep::None: return "none";
    case GtStep::Identify: return "identify";
    case GtStep::Forcewake: return "forcewake";
    case GtStep::Memory: return "memory configuration";
    case GtStep::Ggtt: return "GGTT";
    case GtStep::Pat: return "PAT and GTT workarounds";
    case GtStep::AliasingPpgtt: return "aliasing PPGTT";
    case GtStep::Reset: return "reset";
    case GtStep::Firmware: return "GuC/HuC firmware";
    case GtStep::Engines: return "engines";
    case GtStep::Workarounds: return "workarounds";
    case GtStep::GoldenContexts: return "golden contexts";
    case GtStep::Interrupts: return "interrupts";
    case GtStep::Rc6: return "RC6";
    case GtStep::Rps: return "RPS";
    case GtStep::Fences: return "fences";
    case GtStep::Running: return "running";
  }
  return "?";
}

IntelMemGt::IntelMemGt(const IntelMemDevice& device, const IntelMemGtParts& parts, IIntelMemGtHooks& hooks)
    : device_(device), parts_(parts), hooks_(hooks) {}

MemStatus IntelMemGt::fail(GtStep step, MemStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  undo();
  state_ = State::Stopped;
  return status;
}

// Everything the bring-up enabled, in the reverse order (step 13 back to step 3). Called with the mutex held. The GGTT, PAT and aliasing
// PPGTT have no "off": their contents do nothing without engines, and the next initialize() writes them again.
void IntelMemGt::undo() {
  if (enabled_.rps) {
    (void)parts_.rps->disable();   // best effort: the device may be the reason for the failure
    enabled_.rps = false;
  }
  if (enabled_.rc6) {
    (void)parts_.rc6->disable();
    enabled_.rc6 = false;
  }
  if (enabled_.interrupts) {
    (void)parts_.interrupts->reset();
    enabled_.interrupts = false;
  }
  if (enabled_.engines) {
    hooks_.stop_engines();
    enabled_.engines = false;
  }
  if (enabled_.firmware) {
    hooks_.unload_firmware();
    enabled_.firmware = false;
  }
  if (enabled_.wells) {
    IntelMemForcewake& forcewake = parts_.uncore->forcewake();
    forcewake.put_now(forcewake.domains());
    enabled_.wells = false;
  }
  rc6_enabled_ = false;
  rps_enabled_ = false;
}

// Step 2: from 12.70 the versions come from GMD_ID (the PCI ID before that, which the family unit matched).
MemStatus IntelMemGt::identify() {
  if (device_.graphics_version < 1270) return MemStatus::Ok;
  IntelMemUncore& uncore = *parts_.uncore;
  const uint32_t graphics = uncore.raw_read32(kGmdIdGraphics);
  GmdId id;
  if (!gmd_id_decode(graphics, &id)) [[unlikely]] return graphics == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Invalid;
  if (id.version() != device_.graphics_version) [[unlikely]] return MemStatus::Invalid;
  if (has_media_gt(device_) && device_.media_version != 0) {
    const uint32_t media = uncore.raw_read32(kGmdIdMedia);
    if (!gmd_id_decode(media, &id)) [[unlikely]] return media == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Invalid;
    if (id.version() != device_.media_version) [[unlikely]] return MemStatus::Invalid;
  }
  return MemStatus::Ok;
}

// Step 3.
MemStatus IntelMemGt::forcewake_start() {
  IntelMemUncore& uncore = *parts_.uncore;
  IntelMemForcewake& forcewake = uncore.forcewake();
  if (device_.graphics_version >= 600) {
    const MemStatus reset = from_forcewake(forcewake.reset());
    if (reset != MemStatus::Ok) [[unlikely]] return reset;
  }
  if (!uncore.start()) [[unlikely]] return MemStatus::Dead;
  const MemStatus held = from_forcewake(forcewake.get(forcewake.domains()));
  if (held != MemStatus::Ok) [[unlikely]] return held;
  enabled_.wells = true;
  return MemStatus::Ok;
}

// Step 5 (on resume: the enable sequence again and every entry from the shadow).
MemStatus IntelMemGt::ggtt_setup(bool resume) {
  if (device_.graphics_version < 600) {
    const MemStatus enable = gtt_enable_legacy(device_, *parts_.uncore, config_.bridge);
    if (enable != MemStatus::Ok) [[unlikely]] return enable;
  }
  if (resume) return parts_.ggtt->restore();
  GgttConfig ggtt = config_.ggtt;
  if (ggtt.entries == 0) ggtt.entries = stolen_.ggtt_entries;
  if (ggtt.guc && ggtt.wopcm_bytes == 0) ggtt.wopcm_bytes = stolen_.wopcm_bytes;
  return parts_.ggtt->initialize(ggtt);
}

// Step 6.
MemStatus IntelMemGt::pat_setup() {
  if (device_.graphics_version < 800) return MemStatus::Ok;
  const MemStatus pat = IntelMemPat::program(*parts_.uncore, parts_.mcr);
  // Xe_HP SDV has no PAT table in the document (status file): the GT runs with the hardware's default.
  if (pat != MemStatus::Ok && pat != MemStatus::Unsupported) [[unlikely]] return pat;
  return IntelMemQuirks::apply_gtt_workarounds(*parts_.uncore, config_.uses_64k_pages, config_.uses_2m_pages);
}

// Step 8.
MemStatus IntelMemGt::reset_step() {
  reset_done_ = false;
  if (!parts_.reset) return MemStatus::Ok;
  if (device_.graphics_version < 500 && config_.keep_firmware_framebuffer) return MemStatus::Ok;
  const MemStatus reset = parts_.reset->reset_full(config_.gsc_idle);
  if (reset == MemStatus::Unsupported) return MemStatus::Ok;   // gen 2: no documented reset (15.3)
  if (reset != MemStatus::Ok) [[unlikely]] return reset;
  reset_done_ = true;
  return MemStatus::Ok;
}

// Step 13.
MemStatus IntelMemGt::power_up() {
  if (parts_.interrupts) {
    MemStatus status = parts_.interrupts->reset();
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Interrupts, status);
    enabled_.interrupts = true;
    status = parts_.interrupts->enable();
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Interrupts, status);
  }
  if (parts_.rc6) {
    const MemStatus status = parts_.rc6->enable();
    // Unsupported (none on this part) and NotReady (Broxton / Geminilake firmware did not set RC6 up) leave RC6 off: the GT runs without.
    if (status == MemStatus::Ok) {
      enabled_.rc6 = true;
      rc6_enabled_ = true;
    } else if (status != MemStatus::Unsupported && status != MemStatus::NotReady) [[unlikely]] {
      enabled_.rc6 = true;   // RC_CONTROL may have been written before the failure: disable() clears it
      return fail(GtStep::Rc6, status);
    }
  }
  if (parts_.rps) {
    MemStatus status = parts_.rps->read_limits();
    if (status == MemStatus::Ok) {
      enabled_.rps = true;
      status = parts_.rps->enable();
      if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Rps, status);
      rps_enabled_ = true;
    } else if (status != MemStatus::Unsupported) [[unlikely]] {
      return fail(GtStep::Rps, status);
    }
  }
  IntelMemForcewake& forcewake = parts_.uncore->forcewake();
  forcewake.put(forcewake.domains());
  enabled_.wells = false;
  return MemStatus::Ok;
}

MemStatus IntelMemGt::bring_up(bool resume) {
  failed_step_ = GtStep::None;
  failed_status_ = MemStatus::Ok;
  enabled_ = Enabled{};
  reset_done_ = rc6_enabled_ = rps_enabled_ = false;

  MemStatus status;
  if (!resume) {
    status = identify();
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Identify, status);
  }
  status = forcewake_start();
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Forcewake, status);
  if (!resume) {
    status = probe_stolen(device_, *parts_.uncore, config_.stolen, &stolen_);
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Memory, status);
  }
  status = ggtt_setup(resume);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Ggtt, status);
  status = pat_setup();
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Pat, status);
  if (resume && parts_.fences) {
    status = parts_.fences->restore();
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Fences, status);
  }
  if (parts_.aliasing) {
    if (!resume) {
      status = parts_.aliasing->initialize();
      if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::AliasingPpgtt, status);
    }
    uint32_t bases[16];
    uint32_t count = 0;
    for (EngineClass engine_class : kEngineClasses) {
      for (uint32_t instance = 0; instance < 16 && count < 16; ++instance) {
        uint32_t base = 0;
        if (config_.engines.has(engine_class, instance) && engine_base(device_, engine_class, instance, &base)) bases[count++] = base;
      }
    }
    status = parts_.aliasing->enable(ArrayView<const uint32_t>(bases, count));
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::AliasingPpgtt, status);
  }
  status = reset_step();
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Reset, status);

  status = hooks_.load_firmware(resume);
  enabled_.firmware = true;   // a partial load is undone too
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Firmware, status);
  status = hooks_.start_engines(resume);
  enabled_.engines = true;
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Engines, status);
  status = hooks_.apply_workarounds(resume);
  if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::Workarounds, status);
  if (!resume) {
    status = hooks_.create_golden_contexts();
    if (status != MemStatus::Ok) [[unlikely]] return fail(GtStep::GoldenContexts, status);
  }
  status = power_up();
  if (status != MemStatus::Ok) [[unlikely]] return status;   // power_up() has undone everything
  state_ = State::Running;
  return MemStatus::Ok;
}

MemStatus IntelMemGt::initialize(const IntelMemGtConfig& config) {
  kernel::ScopedMutex lock(mutex_);
  if (!parts_.uncore || !parts_.ggtt) [[unlikely]] return MemStatus::BadArgument;
  if (state_ != State::Stopped) [[unlikely]] return MemStatus::Busy;
  config_ = config;
  stolen_ = StolenLayout{};
  return bring_up(false);
}

MemStatus IntelMemGt::stop() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  // The registers of RPS, RC6 and the interrupts need the wells.
  IntelMemForcewake& forcewake = parts_.uncore->forcewake();
  const MemStatus held = from_forcewake(forcewake.get(forcewake.domains()));
  enabled_.wells = held == MemStatus::Ok;
  enabled_.rps = rps_enabled_;
  enabled_.rc6 = rc6_enabled_;
  enabled_.interrupts = parts_.interrupts != nullptr;
  enabled_.engines = true;
  enabled_.firmware = true;
  undo();
  state_ = State::Stopped;
  return held;
}

MemStatus IntelMemGt::suspend() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  IntelMemForcewake& forcewake = parts_.uncore->forcewake();
  const MemStatus held = from_forcewake(forcewake.get(forcewake.domains()));
  enabled_.wells = held == MemStatus::Ok;
  enabled_.rps = rps_enabled_;
  enabled_.rc6 = rc6_enabled_;
  enabled_.interrupts = parts_.interrupts != nullptr;
  enabled_.engines = true;
  enabled_.firmware = true;
  undo();
  // 6.2: the request registers cleared before suspend (gen 6 and later).
  MemStatus cleared = MemStatus::Ok;
  if (device_.graphics_version >= 600) cleared = from_forcewake(forcewake.reset());
  state_ = State::Suspended;
  if (held != MemStatus::Ok) [[unlikely]] return held;
  return cleared;
}

MemStatus IntelMemGt::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Suspended) [[unlikely]] return MemStatus::NotReady;
  return bring_up(true);
}

}  // namespace hardware::intel_mem
