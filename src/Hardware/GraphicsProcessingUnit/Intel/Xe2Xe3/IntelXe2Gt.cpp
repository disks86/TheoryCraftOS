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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHwconfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EngineSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GtSteps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Workarounds.hpp"

namespace hardware::intel_xe2 {

using intel_uc::UcGucError;

const char* gt_step_name(GtStep step) {
  switch (step) {
    case GtStep::None: return "none";
    case GtStep::Forcewake: return "forcewake";
    case GtStep::Fuses: return "fuses";
    case GtStep::Pat: return "PAT";
    case GtStep::Lists: return "workaround lists";
    case GtStep::Ggtt: return "GGTT";
    case GtStep::StatusPages: return "status pages";
    case GtStep::Firmware: return "firmware";
    case GtStep::Migration: return "migration context";
    case GtStep::ComputeSlices: return "compute slices";
    case GtStep::GtReset: return "GT reset";
    case GtStep::WrongState: return "wrong state";
  }
  return "?";
}

const char* gt_state_name(GtState state) {
  switch (state) {
    case GtState::Off: return "off";
    case GtState::EarlyDone: return "early init done";
    case GtState::Running: return "running";
    case GtState::Suspended: return "suspended";
    case GtState::Wedged: return "wedged";
  }
  return "?";
}

namespace {

constexpr uint32_t kGmdId = 0xD8C;
constexpr uint32_t kDistDbsPopulated = 0xD08;     // GuCHuC.md 5.1, Xe2Xe3.Registers.md
constexpr uint32_t kHwconfigMaxSubslices = 70;    // 6.3: the GuC hardware configuration's attributes
constexpr uint32_t kHwconfigMaxSlices = 1;
constexpr EngineMask kComputeEngines =
    engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Ccs2) | engine_bit(EngineId::Ccs3);

// The GT a mask's engines belong to.
EngineMask engines_of(Gt gt, EngineMask mask) {
  EngineMask out = 0;
  for (const Xe2Engine& e : engines()) {
    const EngineMask bit = engine_bit(e.id);
    out |= (e.gt == gt && (mask & bit) != 0) ? bit : 0u;
  }
  return out;
}

EngineId lowest_compute(EngineMask mask) {
  const EngineMask compute = mask & kComputeEngines;
  return compute == 0 ? EngineId::Count : static_cast<EngineId>(__builtin_ctz(compute));
}

// Holds every well of one GT for a scope; `ok()` false when a well did not wake (nothing is held then).
class AllWells {
 public:
  AllWells(IntelXe2Forcewake& forcewake, Gt gt) : forcewake_(forcewake), gt_(gt), held_(forcewake.get_all(gt) == ForcewakeStatus::Ok) {}
  ~AllWells() {
    if (held_) forcewake_.put_all(gt_);
  }
  AllWells(const AllWells&) = delete;
  AllWells& operator=(const AllWells&) = delete;
  bool ok() const { return held_; }

 private:
  IntelXe2Forcewake& forcewake_;
  const Gt gt_;
  const bool held_;
};

}  // namespace

IntelXe2Gt::IntelXe2Gt(const Xe2GtParts& parts, const Xe2GtConfig& config)
    : parts_(parts),
      config_(config),
      identity_(*config.identity),
      gt_wa_(gt_workarounds(*config.identity, config.gt)),
      primary_wa_(gt_workarounds(*config.identity, Gt::Primary)),
      uc_forcewake_(*parts.forcewake, config.gt),
      gt_registers_(*parts.mmio, config.gt),
      frequency_(*parts.mmio, *parts.forcewake, *parts.time, *config.identity, config.gt) {
  topology_.gt = config.gt;
}

IntelXe2Gt::~IntelXe2Gt() {
  worker_.stop();
  fini();
}

GtCounters IntelXe2Gt::counters() const {
  GtCounters out;
  out.resets = __atomic_load_n(&counters_.resets, __ATOMIC_RELAXED);
  out.failed_resets = __atomic_load_n(&counters_.failed_resets, __ATOMIC_RELAXED);
  out.unhandled_events = __atomic_load_n(&counters_.unhandled_events, __ATOMIC_RELAXED);
  out.unhandled_fast_failures = __atomic_load_n(&counters_.unhandled_fast_failures, __ATOMIC_RELAXED);
  out.log_flushes = __atomic_load_n(&counters_.log_flushes, __ATOMIC_RELAXED);
  out.gsc_loads = __atomic_load_n(&counters_.gsc_loads, __ATOMIC_RELAXED);
  out.list_mismatches = __atomic_load_n(&counters_.list_mismatches, __ATOMIC_RELAXED);
  return out;
}

bool IntelXe2Gt::fail(GtStep step) {
  failed_step_ = step;
  return false;
}

uint32_t IntelXe2Gt::write_back_pat() const { return pat_indices(identity_.graphics_version()).write_back; }

// --- 7.1 step 11

bool IntelXe2Gt::early_init() {
  kernel::ScopedMutex guard(lifecycle_mutex_);
  if (state() != GtState::Off) [[unlikely]] return fail(GtStep::WrongState);
  failed_step_ = GtStep::None;
  const Gt gt = config_.gt;
  // 11.2: the GT well.
  if (parts_.forcewake->get_gt(gt) != ForcewakeStatus::Ok) [[unlikely]] return fail(GtStep::Forcewake);
  // 11.4: steering at rest (multicast); 11.5: the PAT.
  parts_.steering->init(gt);
  const bool pat = program_pat(*parts_.mmio, *parts_.steering, gt, identity_.graphics_version(), identity_.properties().discrete);
  // 11.6
  parts_.forcewake->put_gt(gt);
  if (!pat) [[unlikely]] return fail(GtStep::Pat);
  set_state(GtState::EarlyDone);
  return true;
}

// --- 7.2

bool IntelXe2Gt::read_topology() {
  const Gt gt = config_.gt;
  IntelXe2Mmio& mmio = *parts_.mmio;
  if (mmio.read_gt(gt, kGmdId) == ~uint32_t{0}) [[unlikely]] return false;   // the GT does not answer
  // Step 2: the fuses.
  const Xe2Fuses fuses = read_fuses(mmio, gt, identity_.graphics_version());
  topology_ = compute_topology(gt, identity_.graphics_version(), identity_.media_version(), fuses, config_.gsc_firmware);
  topology_.engines = engines_of(gt, topology_.engines);
  if (topology_.engines == 0) [[unlikely]] return false;
  // 7.4: a media GT whose IP has the GSC engine but no GSC firmware loses gsccs0 and its interrupts.
  const bool gsc_listed = gt == Gt::Media && (media_ip_engines(identity_.media_version()) & engine_bit(EngineId::Gsccs0)) != 0;
  if (gsc_listed && (topology_.engines & engine_bit(EngineId::Gsccs0)) == 0) disable_gsc_interrupts(mmio);
  // Step 3: the steering targets, with n = 4 until the GuC's table is read (discover()).
  targets_ = compute_steer_targets(topology_, identity_.media_version(), dss_per_group(0, 0));
  parts_.steering->set_targets(gt, targets_);
  return true;
}

bool IntelXe2Gt::build_lists() {
  Xe2WaTarget target;
  target.identity = &identity_;
  target.gt = config_.gt;
  target.engines = topology_.engines;
  target.flat_ccs = config_.flat_ccs;
  target.discontiguous_dss = discontiguous_dss_groups(topology_, targets_.dss_per_group);
  if (build_gt_list(target, gt_list_).status != ListStatus::Ok) [[unlikely]] return false;
  for (const Xe2Engine& e : engines()) {
    const uint32_t i = static_cast<uint32_t>(e.id);
    engine_lists_[i].clear();
    whitelists_[i].clear();
    if ((topology_.engines & engine_bit(e.id)) == 0) continue;
    if (build_engine_list(target, e.id, engine_lists_[i]).status != ListStatus::Ok) [[unlikely]] return false;
    if (build_whitelist(target, e.id, whitelists_[i]).status != ListStatus::Ok) [[unlikely]] return false;
  }
  // 7.6: the slice assignment is a function of the fuses; it is programmed at step 18 and named in the ADS (discover()).
  ccs_ = CcsModeResult();
  if ((topology_.engines & kComputeEngines) != 0) ccs_ = compute_ccs_mode(topology_.engines, config_.compute_engines_shared);
  return true;
}

bool IntelXe2Gt::allocate_status_pages() {
  IntelXe2Ggtt& ggtt = *parts_.ggtt;
  for (const Xe2Engine& e : engines()) {
    if ((topology_.engines & engine_bit(e.id)) == 0) continue;
    StatusPage& page = hws_[static_cast<uint32_t>(e.id)];
    if (!page.memory.allocate(*parts_.allocator, kGgttPageBytes, kGgttPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return false;
    const Optional<uint64_t> address = ggtt.allocate(kGgttPageBytes);
    if (!address.has_value()) [[unlikely]] {
      page.memory.release();
      return false;
    }
    if (ggtt.map_contiguous(address.value(), page.memory.bus(), 1, false, write_back_pat()) != GgttStatus::Ok) [[unlikely]] {
      (void)ggtt.release(address.value());
      page.memory.release();
      return false;
    }
    page.ggtt = address.value();
  }
  ggtt.invalidate(parts_.tlb, false);
  return true;
}

void IntelXe2Gt::release_status_pages() {
  bool any = false;
  for (StatusPage& page : hws_) {
    if (page.ggtt != 0) {
      (void)parts_.ggtt->release(page.ggtt);
      any = true;
    }
    page.ggtt = 0;
  }
  if (any) parts_.ggtt->invalidate(parts_.tlb, state() == GtState::Wedged);
  for (StatusPage& page : hws_) page.memory.release();
}

void IntelXe2Gt::program_engines() {
  IntelXe2Mmio& mmio = *parts_.mmio;
  for (const Xe2Engine& e : engines()) {
    if ((topology_.engines & engine_bit(e.id)) == 0) continue;
    const uint32_t i = static_cast<uint32_t>(e.id);
    // Step 14: the engine's list, its status page, the defaults of 7.5, then its whitelist slots (6.4).
    engine_lists_[i].apply(mmio, *parts_.steering, config_.gt);
    __atomic_fetch_add(&counters_.list_mismatches, engine_lists_[i].verify(mmio, *parts_.steering, config_.gt), __ATOMIC_RELAXED);
    if (hws_[i].ggtt != 0) (void)program_status_page(mmio, e.id, hws_[i].ggtt);
    program_engine_defaults(mmio, identity_, e.id, config_.msix, &rcu_mode_written_);
    whitelists_[i].program(mmio, engine_mmio_base(e.id));
  }
}

bool IntelXe2Gt::program_compute_slices() {
  if ((topology_.engines & kComputeEngines) == 0) return true;   // the media GT, or no compute engine fused in
  if (!ccs_.ok) [[unlikely]] return false;
  return program_ccs_mode(*parts_.mmio, ccs_, identity_.graphics_version());
}

void IntelXe2Gt::enable_power_gating() {
  bool guc_power = false;
  if (uc_.has_value()) {
    intel_uc::UcSlpc* slpc = uc_->slpc();
    guc_power = slpc != nullptr && slpc->running() && !uc_->degraded().gucrc;
  }
  powergate_enable(*parts_.mmio, config_.gt, topology_.engines, gt_wa_.no_vcs_subwell_gating_14020316580, guc_power);
}

void IntelXe2Gt::start_tlb() {
  if (!uc_.has_value()) [[unlikely]] return;
  intel_uc::UcTlbFeatures features;
  features.range = true;
  features.page_reclaim_assist = identity_.properties().page_reclaim_hw_assist;
  parts_.tlb->start(config_.gt, uc_->ct(), uc_->guc_firmware().submission_version(), features);
}

void IntelXe2Gt::adjust_idle_delays() {
  for (const Xe2Engine& e : engines()) {
    if ((topology_.engines & engine_bit(e.id)) == 0) continue;
    (void)apply_idle_delay(*parts_.mmio, e.id, clock_, gt_wa_.idle_delay_min_14025941587, gt_wa_.idle_delay_below_maxcnt_16023105232);
  }
}

void IntelXe2Gt::start_frequency() {
  // 15.1 after a GuC load: SLPC runs unless the GuC library degraded it (the GuC then works without frequency management).
  intel_uc::UcSlpc* slpc = uc_.has_value() && !uc_->degraded().slpc ? uc_->slpc() : nullptr;
  if (slpc != nullptr) {
    slpc_.emplace(*slpc);
  } else {
    slpc_.reset();
  }
  const FrequencyStatus status = frequency_.start(slpc_.has_value() ? &*slpc_ : nullptr, parts_.pcode);
  __atomic_store_n(&frequency_status_, static_cast<uint8_t>(status), __ATOMIC_RELEASE);
}

void IntelXe2Gt::stop_frequency() {
  frequency_.stop();
  slpc_.reset();
  __atomic_store_n(&frequency_status_, static_cast<uint8_t>(FrequencyStatus::NotRunning), __ATOMIC_RELEASE);
}

void IntelXe2Gt::restart_registers() {
  IntelXe2Mmio& mmio = *parts_.mmio;
  IntelXe2Steering& steering = *parts_.steering;
  const Gt gt = config_.gt;
  // The order of 7.2's last paragraph without the firmware steps (WOPCM, upload and start are UcGuc's): PAT, step 4, step 5 (and the
  // other workaround step, 10), the GT list, the status pages, MOCS, the engine lists and defaults, the compute slices.
  steering.init(gt);
  (void)program_pat(mmio, steering, gt, identity_.graphics_version(), identity_.properties().discrete);
  (void)apply_gt_workaround_steps(steering, mmio, identity_, gt, config_.flat_ccs);
  gt_list_.apply(mmio, steering, gt);
  __atomic_fetch_add(&counters_.list_mismatches, gt_list_.verify(mmio, steering, gt), __ATOMIC_RELAXED);
  program_mocs(steering, gt, identity_.platform);
  rcu_mode_written_ = false;
  program_engines();
  (void)program_compute_slices();
}

bool IntelXe2Gt::init() {
  kernel::ScopedMutex guard(lifecycle_mutex_);
  if (state() != GtState::EarlyDone) [[unlikely]] return fail(GtStep::WrongState);
  failed_step_ = GtStep::None;
  guc_error_ = UcGucError::Ok;
  const Gt gt = config_.gt;
  IntelXe2Mmio& mmio = *parts_.mmio;
  IntelXe2Steering& steering = *parts_.steering;
  if (!worker_started_) {
    (void)worker_.start(gt == Gt::Media ? "xe2-media-gt" : "xe2-gt", &IntelXe2Gt::work, this);   // false: pumped
    worker_started_ = true;
  }

  // --- With the GT well (steps 2 to 10).
  if (parts_.forcewake->get_gt(gt) != ForcewakeStatus::Ok) [[unlikely]] return fail(GtStep::Forcewake);
  if (!read_topology()) [[unlikely]] {
    parts_.forcewake->put_gt(gt);
    return fail(GtStep::Fuses);
  }
  // Steps 4, 5 and 10.
  (void)apply_gt_workaround_steps(steering, mmio, identity_, gt, config_.flat_ccs);
  // Step 6: the GGTT is the device's (7.1 step 13); the primary GT only checks that its manager exists.
  if (gt == Gt::Primary && !parts_.ggtt->initialised()) [[unlikely]] {
    if (gt_wa_.l2_ways_16023588340) (void)clear_l2_host_ways(steering, primary_wa_);
    parts_.forcewake->put_gt(gt);
    return fail(GtStep::Ggtt);
  }
  // Step 7: the engine and GuC interrupts (the device resets every interrupt register again if the GT fails, 14.2).
  parts_.interrupts->enable_engines(gt);
  parts_.interrupts->enable_guc(gt);
  // Steps 8 and 9 are the topology's engines and its XEHP_FUSE4 bit 20; step 11.1 of 7.1: the lists, now that the engines are known.
  const bool lists = build_lists();
  const uint32_t media_gmd_id = mmio.read_gt(Gt::Media, kGmdId);
  parts_.forcewake->put_gt(gt);
  if (!lists) [[unlikely]] {
    undo_init(false, false);
    return fail(GtStep::Lists);
  }

  // Step 1 (here: the GuC object needs the compute engine count the fuses give).
  Xe2UcOptions uc_options;
  uc_options.psmi_enabled = config_.psmi;
  uc_options.compute_engines = static_cast<uint8_t>(__builtin_popcount(topology_.engines & kComputeEngines));
  uc_options.media_gmd_id = media_gmd_id;
  uc_platform_ = uc_platform(identity_, gt, uc_options);
  intel_uc::UcGucResources resources;
  resources.gt = &gt_registers_;
  resources.time = parts_.time;
  resources.allocator = parts_.allocator;
  resources.ggtt = parts_.uc_ggtt;
  resources.forcewake = &uc_forcewake_;
  resources.firmware = parts_.firmware;
  uc_.emplace(resources, static_cast<intel_uc::IUcGucOwner&>(*this), uc_platform_, config_.guc);

  // --- With every well (steps 11 to 20).
  {
    AllWells wells(*parts_.forcewake, gt);
    if (!wells.ok()) [[unlikely]] {
      undo_init(true, false);
      return fail(GtStep::Forcewake);
    }
    // Step 11: the GT list; step 12: the clock; step 13: MOCS.
    gt_list_.apply(mmio, steering, gt);
    __atomic_fetch_add(&counters_.list_mismatches, gt_list_.verify(mmio, steering, gt), __ATOMIC_RELAXED);
    clock_ = read_clock(mmio, gt);
    program_mocs(steering, gt, identity_.platform);
    // Step 14.
    if (!allocate_status_pages()) [[unlikely]] {
      undo_init(true, false);
      return fail(GtStep::StatusPages);
    }
    rcu_mode_written_ = false;
    program_engines();
    // Step 15 (MOCS and PAT are programmed: the GuC may start). Step 19 runs inside it (record_golden_contexts).
    guc_error_ = uc_->init();
    if (guc_error_ != UcGucError::Ok) [[unlikely]] {
      undo_init(true, false);
      return fail(GtStep::Firmware);
    }
    start_tlb();
    start_frequency();
    // 7.5: the idle delay, after the GuC reported its own values.
    adjust_idle_delays();
    // Step 16 does not apply (no page faults). Step 17.
    if (!parts_.client->create_migration(gt)) [[unlikely]] {
      undo_init(true, false);
      return fail(GtStep::Migration);
    }
    // Step 18.
    if (!program_compute_slices()) [[unlikely]] {
      undo_init(true, true);
      return fail(GtStep::ComputeSlices);
    }
    // Step 20: power gating; GuC power control was started by the GuC load (SLPC and GuC RC).
    enable_power_gating();
  }
  set_state(GtState::Running);
  return true;
}

void IntelXe2Gt::undo_init(bool guc_made, bool migration_made) {
  const Gt gt = config_.gt;
  if (migration_made) parts_.client->destroy_migration(gt);
  if (guc_made && uc_.has_value()) {
    stop_frequency();
    parts_.tlb->stop(gt);
    uc_->unload();
    uc_.reset();
  }
  {
    AllWells wells(*parts_.forcewake, gt);
    if (wells.ok()) {
      powergate_disable(*parts_.mmio, gt);
      if (gt == Gt::Primary) (void)clear_l2_host_ways(*parts_.steering, primary_wa_);
    }
  }
  release_status_pages();
  rcu_mode_written_ = false;
}

// --- 15.3, 15.4

bool IntelXe2Gt::suspend() {
  kernel::ScopedMutex guard(lifecycle_mutex_);
  if (state() != GtState::Running) [[unlikely]] return fail(GtStep::WrongState);
  const Gt gt = config_.gt;
  parts_.client->stop_scheduling(gt);
  AllWells wells(*parts_.forcewake, gt);
  if (!wells.ok()) [[unlikely]] return fail(GtStep::Forcewake);
  // Stopping the GuC also ends GuC-controlled RC6 (15.3 step 5). A failure is reported but the GT is suspended all the same.
  stop_frequency();
  guc_error_ = uc_->suspend();
  parts_.tlb->stop(gt);
  powergate_disable(*parts_.mmio, gt);
  if (gt == Gt::Primary) (void)clear_l2_host_ways(*parts_.steering, primary_wa_);
  set_state(GtState::Suspended);
  return true;
}

bool IntelXe2Gt::resume(bool lost_state) {
  kernel::ScopedMutex guard(lifecycle_mutex_);
  if (state() != GtState::Suspended) [[unlikely]] return fail(GtStep::WrongState);
  const Gt gt = config_.gt;
  AllWells wells(*parts_.forcewake, gt);
  if (!wells.ok()) [[unlikely]] return fail(GtStep::Forcewake);
  // 15.3 resume step 2: C6 off until the GuC is back (RC_CONTROL and RC_STATE written 0; no GuC to ask).
  (void)rc6_take_back(*parts_.mmio, gt, nullptr);
  // Step 5: the restart sequence, then the firmware (guc_restarted() turns power gating on and wakes the client).
  restart_registers();
  if (lost_state && gsc_ != nullptr) gsc_->lost_power();
  guc_error_ = uc_->resume();
  if (guc_error_ != UcGucError::Ok) [[unlikely]] {
    set_state(GtState::Wedged);
    parts_.client->wedged(gt);
    return fail(GtStep::Firmware);
  }
  set_state(GtState::Running);
  return true;
}

bool IntelXe2Gt::reset() {
  kernel::ScopedMutex guard(lifecycle_mutex_);
  return reset_locked();
}

bool IntelXe2Gt::reset_locked() {
  if (state() != GtState::Running) [[unlikely]] return fail(GtStep::WrongState);
  // UcGuc::recover: reset_gt() (steps 1 to 4 without the firmware), the reload, then guc_restarted() (step 5).
  guc_error_ = uc_->recover();
  if (guc_error_ == UcGucError::Ok) return true;
  // The device is wedged: nothing runs until the driver is reloaded or the bus is reset.
  set_state(GtState::Wedged);
  parts_.tlb->stop(config_.gt);
  stop_frequency();
  parts_.client->wedged(config_.gt);
  return fail(GtStep::GtReset);
}

void IntelXe2Gt::fini() {
  kernel::ScopedMutex guard(lifecycle_mutex_);
  const GtState now = state();
  if (now == GtState::Off) return;
  set_state(GtState::Off);   // the interrupt path stops handing the GuC its vector
  if (now == GtState::Running || now == GtState::Suspended || now == GtState::Wedged) {
    parts_.client->stop_scheduling(config_.gt);
    parts_.client->destroy_migration(config_.gt);
    undo_init(true, false);
  }
}

// --- GSC and interrupts

void IntelXe2Gt::attach_gsc(intel_uc::UcGsc* gsc, intel_uc::IUcCsmeProxy* csme) {
  {
    kernel::ScopedMutex guard(lifecycle_mutex_);
    gsc_ = gsc;
    csme_ = csme;
  }
  // A load the GuC asked for before the GSC engine existed.
  if (gsc != nullptr && __atomic_load_n(&want_gsc_, __ATOMIC_ACQUIRE) != 0) worker_.signal();
}

void IntelXe2Gt::guc_interrupt(uint16_t bits) {
  // During init the GuC library drains its channel itself; afterwards the GuC object exists until fini() (which the device runs only
  // after the interrupt line is detached).
  const GtState now = state();
  if (now != GtState::Running && now != GtState::Suspended) return;
  uc_->handle_interrupt(bits);
}

// --- The worker

void IntelXe2Gt::work(void* context) { static_cast<IntelXe2Gt*>(context)->run_work(); }

void IntelXe2Gt::run_work() {
  if (__atomic_exchange_n(&want_reset_, 0u, __ATOMIC_ACQ_REL) != 0) {
    kernel::ScopedMutex guard(lifecycle_mutex_);
    if (state() == GtState::Running) (void)reset_locked();
  }
  if (__atomic_exchange_n(&want_log_, 0u, __ATOMIC_ACQ_REL) != 0) {
    kernel::ScopedMutex guard(lifecycle_mutex_);
    if (state() == GtState::Running && uc_.has_value()) {
      intel_uc::UcGucLog& log = uc_->log();
      bool did = false;
      if (log.flush_pending()) did = log.flush(&uc_->ct(), parts_.log_sink) == intel_uc::UcLogStatus::Ok;
      if (log.capture_pending()) did = (log.read_capture(parts_.log_sink) == intel_uc::UcLogStatus::Ok) || did;
      if (did) __atomic_fetch_add(&counters_.log_flushes, 1u, __ATOMIC_RELAXED);
    }
  }
  if (__atomic_load_n(&want_gsc_, __ATOMIC_ACQUIRE) != 0) {
    kernel::ScopedMutex guard(lifecycle_mutex_);
    // Without the GSC object the request stays until attach_gsc().
    if (gsc_ != nullptr && state() == GtState::Running && uc_.has_value()) {
      __atomic_store_n(&want_gsc_, 0u, __ATOMIC_RELEASE);
      // 8.4: the GSC well, and with workaround 14018094691 every well of the primary GT, while the GSC firmware loads.
      IntelXe2GscLoadHold hold(*parts_.forcewake, identity_);
      if (hold.acquire() == ForcewakeStatus::Ok) {
        if (uc_->load_gsc(*gsc_, csme_) == intel_uc::UcGscStatus::Ok) __atomic_fetch_add(&counters_.gsc_loads, 1u, __ATOMIC_RELAXED);
      }
    }
  }
}

// --- IUcGucOwner

bool IntelXe2Gt::discover(ConstByteView hwconfig, intel_uc::UcGucGtDescription* out) {
  // 6.3: n from the GuC's table (attributes 70 and 1), 4 when either is missing.
  uint32_t subslices = 0, slices = 0;
  if (!intel_uc::uc_hwconfig_value(hwconfig, kHwconfigMaxSubslices, &subslices)) subslices = 0;
  if (!intel_uc::uc_hwconfig_value(hwconfig, kHwconfigMaxSlices, &slices)) slices = 0;
  targets_ = compute_steer_targets(topology_, identity_.media_version(), dss_per_group(subslices, slices));
  parts_.steering->set_targets(config_.gt, targets_);
  build_ads_engines();
  *out = description_;
  return true;
}

void IntelXe2Gt::build_ads_engines() {
  const Gt gt = config_.gt;
  description_ = intel_uc::UcGucGtDescription();
  uint8_t logical[intel_uc::kUcEngineClasses] = {};
  bool class_present[intel_uc::kUcEngineClasses] = {};
  const EngineId ccs_holder = ccs_.ok ? lowest_compute(topology_.engines) : EngineId::Count;
  ads_engine_count_ = 0;
  for (const Xe2Engine& e : engines()) {
    if ((topology_.engines & engine_bit(e.id)) == 0) continue;
    const uint32_t i = static_cast<uint32_t>(e.id);
    const uint8_t cls = guc_class(e.engine_class);
    // The engine's save/restore list as the GuC reads it: GT-relative offsets (the GuC addresses its own GT), masked registers flagged,
    // replicated ones with the instance this unit steers their reads to.
    const ArrayView<const Xe2SavedRegister> entries = engine_lists_[i].entries();
    uint32_t n = 0;
    for (const Xe2SavedRegister& entry : entries) {
      intel_uc::UcMmioReg& reg = ads_registers_[i][n++];
      reg.offset = entry.offset;
      reg.flags = (entry.flags & kSaveMasked) != 0 ? intel_uc::kUcRegMasked : 0u;
      const bool mcr = (entry.flags & kSaveMcr) != 0 || parts_.steering->replicated(gt, entry.offset);
      if (mcr) {
        const SteerTarget t = parts_.steering->read_target(gt, entry.offset);
        reg.flags |= intel_uc::uc_reg_steering(t.group, t.instance);
      }
    }
    intel_uc::UcAdsEngine& ads = ads_engines_[ads_engine_count_++];
    ads = intel_uc::UcAdsEngine();
    ads.guc_class = cls;
    ads.physical = e.instance;
    ads.logical = logical[cls]++;
    ads.mmio_base = e.base;
    ads.holds_ccs_mode = e.id == ccs_holder;
    ads.registers = ArrayView<const intel_uc::UcMmioReg>(ads_registers_[i], n);
    class_present[cls] = true;
  }
  description_.ads.engines = ArrayView<const intel_uc::UcAdsEngine>(ads_engines_, ads_engine_count_);

  // The golden image of each class: the status page and the register image (10.2), plus the indirect ring state page where this GT's
  // contexts use it (10.5); the GuC replays what follows the status page.
  const intel_uc::UcVersion submission = uc_.has_value() ? uc_->guc_firmware().submission_version() : intel_uc::UcVersion{};
  const bool indirect = indirect_ring_state_usable(identity_, gt, gt_wa_.guc_flag_900e_14025515070, submission.major, submission.minor);
  for (const Xe2Engine& e : engines()) {
    const uint8_t cls = guc_class(e.engine_class);
    if (!class_present[cls] || description_.ads.golden[cls].context_bytes != 0) continue;
    const uint32_t pages = 1 + context_image_pages(e.engine_class, identity_.graphics_version()) + (indirect ? 1u : 0u);
    description_.ads.golden[cls].context_bytes = pages * kContextPageBytes;
    description_.ads.golden[cls].register_state_bytes = kContextPageBytes;
  }
  description_.ads.page_faults = false;

  description_.fill.wa_options = guc_klv_options(config_.multi_queue_disabled);
  description_.fill.dist_dbs_populated = identity_.properties().discrete ? 0u : parts_.mmio->read_gt(gt, kDistDbsPopulated);
  description_.opt_in.uncorrectable_error_supported =
      gt == Gt::Primary ? identity_.graphics->uncorrectable_error_reporting : identity_.media->uncorrectable_error_reporting;
  description_.opt_in.exposed_compute_engines =
      gt == Gt::Primary && ccs_.ok ? static_cast<uint8_t>(__builtin_popcount(ccs_.exposed & kComputeEngines)) : 0;
  description_.l2flush_opt = false;
  description_.pxp_ctl = false;
}

bool IntelXe2Gt::record_golden_contexts(intel_uc::UcAds& ads) { return parts_.client->record_golden_contexts(config_.gt, ads); }

bool IntelXe2Gt::reset_gt() {
  const Gt gt = config_.gt;
  // 15.4 step 1: the scheduler stopped, outstanding invalidations done (the reset empties the TLBs).
  parts_.client->stop_scheduling(gt);
  parts_.tlb->stop(gt);
  stop_frequency();
  AllWells wells(*parts_.forcewake, gt);
  if (!wells.ok()) [[unlikely]] {
    __atomic_fetch_add(&counters_.failed_resets, 1u, __ATOMIC_RELAXED);
    return false;
  }
  // Step 2: power gating and RC6 off (the GuC is not answering: RC6 is taken back by MMIO alone).
  powergate_disable(*parts_.mmio, gt);
  (void)rc6_take_back(*parts_.mmio, gt, nullptr);
  // Step 3.
  if (gt_full_reset(*parts_.mmio, *parts_.time, gt) != GtResetStatus::Ok) [[unlikely]] {
    __atomic_fetch_add(&counters_.failed_resets, 1u, __ATOMIC_RELAXED);
    return false;
  }
  // Step 4 up to the firmware: UcGuc does WOPCM, upload and start next.
  restart_registers();
  __atomic_fetch_add(&counters_.resets, 1u, __ATOMIC_RELAXED);
  return true;
}

void IntelXe2Gt::guc_restarted() {
  start_tlb();
  start_frequency();
  {
    AllWells wells(*parts_.forcewake, config_.gt);
    if (wells.ok()) {
      adjust_idle_delays();
      enable_power_gating();
    }
  }
  parts_.client->guc_restarted(config_.gt);
}

void IntelXe2Gt::request_reset() {
  __atomic_store_n(&want_reset_, 1u, __ATOMIC_RELEASE);
  worker_.signal();
}

void IntelXe2Gt::reset_requested(intel_uc::UcGucResetCause) { request_reset(); }

void IntelXe2Gt::on_guc_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  if (parts_.tlb->handle_event(config_.gt, action, payload)) return;
  if (parts_.client->on_guc_event(config_.gt, action, data0, payload)) return;
  __atomic_fetch_add(&counters_.unhandled_events, 1u, __ATOMIC_RELAXED);
}

void IntelXe2Gt::on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) {
  if (parts_.client->on_fast_request_failed(config_.gt, fence, action, error, hint)) return;
  __atomic_fetch_add(&counters_.unhandled_fast_failures, 1u, __ATOMIC_RELAXED);
}

void IntelXe2Gt::log_work_ready() {
  __atomic_store_n(&want_log_, 1u, __ATOMIC_RELEASE);
  worker_.signal();
}

void IntelXe2Gt::gsc_load_ready() {
  __atomic_store_n(&want_gsc_, 1u, __ATOMIC_RELEASE);
  worker_.signal();
}

}  // namespace hardware::intel_xe2
