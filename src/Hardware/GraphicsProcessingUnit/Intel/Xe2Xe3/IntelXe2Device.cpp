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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

const char* device_step_name(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "none";
    case DeviceStep::Arguments: return "arguments";
    case DeviceStep::Match: return "PCI match";
    case DeviceStep::Survivability: return "power controller";
    case DeviceStep::LocalMemory: return "local memory";
    case DeviceStep::Identify: return "GMD_ID";
    case DeviceStep::EarlyGt: return "GT early init";
    case DeviceStep::Ggtt: return "GGTT";
    case DeviceStep::Gt: return "GT init";
    case DeviceStep::WrongState: return "wrong state";
  }
  return "?";
}

const char* device_state_name(DeviceState state) {
  switch (state) {
    case DeviceState::Off: return "off";
    case DeviceState::Survivability: return "survivability mode";
    case DeviceState::Running: return "running";
    case DeviceState::Suspended: return "suspended";
    case DeviceState::Failed: return "failed";
  }
  return "?";
}

namespace {

constexpr uint32_t kGmdId = 0xD8C;
constexpr uint32_t kFlatCcsBaseLower = 0x8800;   // XE2_FLAT_CCS_BASE_RANGE_LOWER (steered), bit 0: enabled (7.1 step 15)
constexpr uint32_t kStolenWopcmShift = 7;        // STOLEN_RESERVED bits 9:7 (9.1)
constexpr uint32_t kStolenWopcmMask = 7;

}  // namespace

IntelXe2Device::IntelXe2Device(const Xe2DeviceParts& parts, const Xe2DeviceOptions& options) : parts_(parts), options_(options) {}

IntelXe2Device::~IntelXe2Device() { fini(); }

bool IntelXe2Device::fail(DeviceStep step) {
  failed_step_ = step;
  return false;
}

IntelXe2Gt* IntelXe2Device::gt(Gt which) {
  const uint32_t i = which == Gt::Media ? 1u : 0u;
  return i < gt_count_ && gts_[i].has_value() ? &*gts_[i] : nullptr;
}

void IntelXe2Device::drop_objects() {
  for (Optional<IntelXe2Gt>& g : gts_) g.reset();
  gt_count_ = 0;
  uc_ggtt_ = nullptr;
  own_uc_ggtt_.reset();
  tlb_.reset();
  interrupts_.reset();
  ggtt_.reset();
  scratch_.release();
  steering_.reset();
  forcewake_.reset();
  hw_error_.reset();
  survivability_.reset();
  pcode_.reset();
  mmio_.reset();
}

bool IntelXe2Device::probe_memory() {
  IntelXe2Mmio& mmio = *mmio_;
  local_ = Xe2LocalMemory();
  stolen_ = Xe2Stolen();
  const Xe2PlatformProperties& p = identity_.properties();
  if (p.discrete) {
    // 9.1: the tile's memory (it also probes flat CCS against the platform's claim).
    if (probe_local_memory(mmio, *steering_, identity_, 0, pci_.bar2_size, &local_) != MemoryStatus::Ok) [[unlikely]] return false;
    flat_ccs_ = local_.flat_ccs;
    // A stolen area that does not exist or cannot be used is not an error: the driver does without (9.1).
    if (probe_stolen_discrete(mmio, local_, pci_.bar2_size, &stolen_) != MemoryStatus::Ok) stolen_ = Xe2Stolen();
  } else {
    // 7.1 step 15 on integrated parts (the platform claims flat CCS; the firmware may have turned it off).
    flat_ccs_ = p.has_flat_ccs && (steering_->read_steered(Gt::Primary, kFlatCcsBaseLower) & 1u) != 0;
    if (probe_stolen_integrated(mmio, identity_, pci_.bar2_base, pci_.bar2_size, &stolen_) != MemoryStatus::Ok) stolen_ = Xe2Stolen();
  }
  return true;
}

bool IntelXe2Device::init_ggtt() {
  IntelXe2Mmio& mmio = *mmio_;
  // The WOPCM size: the GuC cannot use GGTT addresses below it (9.1, 9.2).
  const uint32_t reserved = mmio.read32(reg::kStolenReserved);
  uint64_t wopcm = 0;
  if (reserved == 0xFFFFFFFFu || !decode_wopcm_size((reserved >> kStolenWopcmShift) & kStolenWopcmMask, &wopcm)) [[unlikely]] return false;
  // The scratch page every unused entry points at (system memory, write-back).
  if (!scratch_.allocate(*parts_.allocator, kGgttPageBytes, kGgttPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  scratch_.view().fill(0);
  driver::dma_clean(scratch_.view());
  Xe2GgttConfig config;
  config.size_bytes = options_.ggtt_bytes;
  config.wopcm_bytes = wopcm;
  config.scratch_address = scratch_.bus();
  config.scratch_device_memory = false;
  config.write_back_pat = pat_indices(identity_.graphics_version()).write_back;
  config.has_media_gt = gt_count_ > 1;
  config.flush_wa = ggtt_flush_workaround(identity_);
  config.shadow_allocator = parts_.allocator;   // 15.3: the copies a resume after D3cold writes back
  ggtt_.emplace(mmio, config);
  if (ggtt_->init() != GgttStatus::Ok) [[unlikely]] {
    ggtt_.reset();
    scratch_.release();
    return false;
  }
  return true;
}

bool IntelXe2Device::probe(const Xe2PciInfo& pci) {
  const DeviceState now = state();
  if (now != DeviceState::Off && now != DeviceState::Failed) [[unlikely]] return fail(DeviceStep::WrongState);
  failed_step_ = DeviceStep::None;
  identify_status_ = IdentifyStatus::Ok;
  __atomic_store_n(&wedged_, false, __ATOMIC_RELEASE);
  pci_ = pci;
  if (parts_.bar0 == nullptr || parts_.time == nullptr || parts_.allocator == nullptr || parts_.client == nullptr) [[unlikely]] {
    set_state(DeviceState::Failed);
    return fail(DeviceStep::Arguments);
  }

  // Step 1.
  Xe2PciId id{};
  const PciMatch match = match_pci(pci.vendor, pci.device, pci.class_code, pci.subclass, pci.force, &id);
  if (match != PciMatch::Match) [[unlikely]] {
    set_state(DeviceState::Failed);
    return fail(DeviceStep::Match);
  }
  identity_ = Xe2Identity();
  identity_.platform = id.platform;
  identity_.subplatform = id.subplatform;
  identity_.device_id = pci.device;
  identity_.pci_revision = pci.revision;
  const Xe2PlatformProperties& p = identity_.properties();

  // Step 3 is the caller's; the register access with the dummy-write workaround once the steppings are known.
  mmio_.emplace(*parts_.bar0, false);
  pcode_.emplace(*mmio_, *parts_.time);
  survivability_.emplace(*mmio_, *pcode_, static_cast<IXe2WedgeSink&>(*this), id.platform, false);

  // Step 5.
  const SurvivabilityBoot boot = survivability_->boot_check(options_.force_survivability, options_.ready_timeout_us);
  if (boot.decision == SurvivabilityDecision::Enter) {
    // Only the flash update and the status reads remain (15.6); no GT is brought up.
    set_state(DeviceState::Survivability);
    return true;
  }
  if (boot.decision == SurvivabilityDecision::FailProbe) [[unlikely]] {
    drop_objects();
    set_state(DeviceState::Failed);
    return fail(DeviceStep::Survivability);
  }
  // Step 6.
  if (p.discrete && !local_memory_initialised(*mmio_)) [[unlikely]] {
    drop_objects();
    set_state(DeviceState::Failed);
    return fail(DeviceStep::LocalMemory);
  }
  // Step 7, then step 2.
  identify_status_ = identify(id, pci.revision, mmio_->read_gt(Gt::Primary, kGmdId), mmio_->read_gt(Gt::Media, kGmdId), &identity_);
  if (identify_status_ != IdentifyStatus::Ok) [[unlikely]] {
    drop_objects();
    set_state(DeviceState::Failed);
    return fail(DeviceStep::Identify);
  }
  const Xe2DeviceWorkarounds wa = device_workarounds(identity_);
  mmio_->set_dummy_writes(wa.dummy_read_writes_15015404425);
  // Step 8: the display block is the display unit's; the version the platform is expected to have.
  identity_.display_version = p.has_display ? expected_display_version(identity_.platform) : 0;
  // Steps 9 and 12.
  page_tables_cached_ = intel_xe2::page_tables_cached(identity_);
  hw_error_.emplace(*mmio_, hw_error_mode(identity_), *survivability_);

  // Step 11: the per-device objects of the GTs, then each GT's early init.
  gt_count_ = p.gts_per_tile >= 2 ? 2u : 1u;
  const EngineMask media_engines = media_ip_engines(identity_.media_version());
  forcewake_.emplace(*mmio_, *parts_.time, identity_, media_engines);
  steering_.emplace(*mmio_, *parts_.time, identity_.graphics_version(), identity_.media_version());
  tlb_.emplace(*parts_.time);
  if (!init_ggtt()) [[unlikely]] {   // step 13 (needed by GT init only, but its failure is cheaper to find before the GTs run)
    drop_objects();
    set_state(DeviceState::Failed);
    return fail(DeviceStep::Ggtt);
  }
  // Step 15 and 16 (steered reads need the steering of the primary GT, set up by its early init below; the semaphore protocol
  // makes them safe already).
  if (!probe_memory()) [[unlikely]] {
    drop_objects();
    set_state(DeviceState::Failed);
    return fail(DeviceStep::LocalMemory);
  }
  intel_uc::IUcGgtt* uc_ggtt = parts_.uc_ggtt;
  if (uc_ggtt == nullptr) {
    own_uc_ggtt_.emplace(*ggtt_, *parts_.allocator, pat_indices(identity_.graphics_version()).write_back, &*tlb_, parts_.stolen);
    uc_ggtt = &*own_uc_ggtt_;
  }
  uc_ggtt_ = uc_ggtt;
  interrupts_.emplace(*mmio_, *parts_.time, identity_.graphics_version(), graphics_ip_engines(identity_.graphics_version()) | media_engines,
                      p.pxp, options_.msix);
  for (uint32_t i = 0; i < gt_count_; ++i) {
    Xe2GtParts gp;
    gp.mmio = &*mmio_;
    gp.forcewake = &*forcewake_;
    gp.steering = &*steering_;
    gp.ggtt = &*ggtt_;
    gp.interrupts = &*interrupts_;
    gp.tlb = &*tlb_;
    gp.uc_ggtt = uc_ggtt;
    gp.time = parts_.time;
    gp.allocator = parts_.allocator;
    gp.firmware = parts_.firmware;
    gp.client = parts_.client;
    gp.log_sink = parts_.log_sink;
    gp.pcode = pcode_.has_value() ? &*pcode_ : nullptr;
    Xe2GtConfig gc;
    gc.identity = &identity_;
    gc.gt = i == 0 ? Gt::Primary : Gt::Media;
    gc.msix = options_.msix;
    gc.flat_ccs = flat_ccs_;
    gc.gsc_firmware = options_.gsc_firmware;
    gc.psmi = options_.psmi;
    gc.multi_queue_disabled = options_.multi_queue_disabled;
    gc.compute_engines_shared = options_.compute_engines_shared;
    gc.guc = options_.guc;
    gts_[i].emplace(gp, gc);
    if (!gts_[i]->early_init()) [[unlikely]] {
      gt_failed_ = gc.gt;
      drop_objects();
      set_state(DeviceState::Failed);
      return fail(DeviceStep::EarlyGt);
    }
  }
  // Step 17: errors left from before the driver loaded (14.5).
  hw_error_->scan_at_load();
  // Step 19.
  interrupts_->reset();
  // Step 20: the primary GT, then the media GT.
  for (uint32_t i = 0; i < gt_count_; ++i) {
    if (!gts_[i]->init()) [[unlikely]] {
      gt_failed_ = gts_[i]->gt();
      teardown(i, true);
      set_state(DeviceState::Failed);
      return fail(DeviceStep::Gt);
    }
  }
  interrupts_->post_install();
  // Step 22.
  if (p.preproduction_detection) preproduction_ = (mmio_->read32(reg::kFuse2) & reg::kProductionHw) == 0;
  set_state(DeviceState::Running);
  return true;
}

void IntelXe2Device::teardown(uint32_t gts_inited, bool interrupts_reset) {
  for (uint32_t i = gts_inited; i-- > 0;) {
    if (gts_[i].has_value()) gts_[i]->fini();
  }
  // The backend's contexts live in GGTT memory (the parts' or this device's IntelXe2UcGgtt): it lets go of them before both go.
  if (parts_.client != nullptr) parts_.client->release_memory();
  if (interrupts_reset && interrupts_.has_value()) interrupts_->reset();
  drop_objects();
}

void IntelXe2Device::fini() {
  const DeviceState now = state();
  if (now == DeviceState::Off) return;
  const bool brought_up = now == DeviceState::Running || now == DeviceState::Suspended;
  if (brought_up) teardown(gt_count_, true);
  // 7.1 step 14: the function-level reset at removal (15.5) leaves the device as the firmware would. Not in survivability mode (the
  // device is waiting for a firmware flash) nor after a failed probe (which already undid its steps).
  if (options_.flr_at_removal && brought_up) {
    IntelXe2Mmio flr_mmio(*parts_.bar0, false);
    (void)function_level_reset(flr_mmio, *parts_.time);
  }
  drop_objects();
  set_state(DeviceState::Off);
}

bool IntelXe2Device::suspend() {
  if (state() != DeviceState::Running) [[unlikely]] return fail(DeviceStep::WrongState);
  bool ok = true;
  for (uint32_t i = gt_count_; i-- > 0;) ok = gts_[i]->suspend() && ok;
  interrupts_->reset();
  set_state(DeviceState::Suspended);
  return ok;
}

bool IntelXe2Device::resume(bool lost_state) {
  if (state() != DeviceState::Suspended) [[unlikely]] return fail(DeviceStep::WrongState);
  if (lost_state) {
    // 15.3 resume after a power loss (D3cold). Step 1: a discrete part's power controller must be ready again (6.5), and its
    // local memory trained (7.1 step 6) before anything in it is used.
    if (discrete()) {
      if (pcode_->wait_discrete_ready(options_.ready_timeout_us) != PcodeStatus::Ok) [[unlikely]] return fail(DeviceStep::Survivability);
      if (!local_memory_initialised(*mmio_)) [[unlikely]] return fail(DeviceStep::LocalMemory);
    }
    // Step 3: the GGTT from its copies. The GuCs are not running yet, so the invalidation goes by MMIO (9.2). The frequency caps of
    // workaround 22019338487 belong to a restore while SLPC runs; here no GuC sets a frequency yet (see the status file).
    if (ggtt_->restore() != GgttStatus::Ok) [[unlikely]] return fail(DeviceStep::Ggtt);
    ggtt_->invalidate(nullptr, false);
    __atomic_fetch_add(&ggtt_restores_, 1u, __ATOMIC_RELAXED);
  }
  interrupts_->reset();
  bool ok = true;
  for (uint32_t i = 0; i < gt_count_; ++i) {
    if (!gts_[i]->resume(lost_state)) [[unlikely]] {
      gt_failed_ = gts_[i]->gt();
      ok = false;
    }
  }
  interrupts_->post_install();
  set_state(DeviceState::Running);
  if (!ok) [[unlikely]] return fail(DeviceStep::Gt);
  return true;
}

bool IntelXe2Device::handle_interrupt() {
  const DeviceState now = state();
  if (now != DeviceState::Running || !interrupts_.has_value()) return false;
  return interrupts_->handle(static_cast<IXe2InterruptSink&>(*this));
}

// --- IXe2WedgeSink

void IntelXe2Device::declare_wedged(WedgeRecovery recovery) {
  __atomic_store_n(&wedged_, true, __ATOMIC_RELEASE);
  if (parts_.wedge != nullptr) parts_.wedge->declare_wedged(recovery);
}

// --- IXe2InterruptSink

void IntelXe2Device::guc_interrupt(Gt which, uint16_t bits) {
  IntelXe2Gt* g = gt(which);
  if (g != nullptr) g->guc_interrupt(bits);
}

void IntelXe2Device::hardware_error(uint32_t severities) {
  if (hw_error_.has_value()) hw_error_->handle(severities);
}

void IntelXe2Device::engine_interrupt(EngineId engine, uint16_t bits) {
  if (parts_.events != nullptr) return parts_.events->engine_interrupt(engine, bits);
  __atomic_fetch_add(&dropped_interrupts_, 1u, __ATOMIC_RELAXED);
}

void IntelXe2Device::other_interrupt(Xe2IrqOther source, uint16_t bits) {
  if (parts_.events != nullptr) return parts_.events->other_interrupt(source, bits);
  __atomic_fetch_add(&dropped_interrupts_, 1u, __ATOMIC_RELAXED);
}

void IntelXe2Device::tile0_interrupt(Xe2Tile0Source source) {
  if (parts_.events != nullptr) return parts_.events->tile0_interrupt(source);
  __atomic_fetch_add(&dropped_interrupts_, 1u, __ATOMIC_RELAXED);
}

void IntelXe2Device::gunit_misc_interrupt(uint32_t identity) {
  if (parts_.events != nullptr) return parts_.events->gunit_misc_interrupt(identity);
  __atomic_fetch_add(&dropped_interrupts_, 1u, __ATOMIC_RELAXED);
}

void IntelXe2Device::unknown_identity(uint32_t word, uint32_t identity) {
  if (parts_.events != nullptr) return parts_.events->unknown_identity(word, identity);
  __atomic_fetch_add(&dropped_interrupts_, 1u, __ATOMIC_RELAXED);
}

}  // namespace hardware::intel_xe2
