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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Stack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"

namespace hardware::intel_xe2 {

namespace {

Xe2DeviceParts device_parts(const Xe2StackParts& parts, IXe2GtClient* client, IXe2WedgeSink* wedge, IXe2InterruptSink* events) {
  Xe2DeviceParts d;
  d.bar0 = parts.bar0;
  d.time = parts.time;
  d.allocator = parts.allocator;
  d.firmware = parts.firmware;
  d.client = client;
  d.wedge = wedge;
  d.events = events;
  d.log_sink = parts.log_sink;
  d.uc_ggtt = parts.uc_ggtt;
  return d;
}

}  // namespace

IntelXe2Stack::IntelXe2Stack(const Xe2StackParts& parts, const Xe2StackOptions& options)
    : parts_(parts),
      options_(options),
      device_(device_parts(parts, static_cast<IXe2GtClient*>(this), static_cast<IXe2WedgeSink*>(this), static_cast<IXe2InterruptSink*>(this)),
              options.device) {
  // The VMs' storage lives as long as the stack: the backend keeps pointers to it from its creation (the golden recording) on, and a
  // VM is built only at its GT's create_migration, after that.
  if (parts_.allocator) {
    for (Optional<IntelXe2Migrate>& m : migrate_) m.emplace(*parts_.allocator);
  }
}

IntelXe2Stack::~IntelXe2Stack() { stop(); }

const IntelXe2Migrate* IntelXe2Stack::migrate(Gt gt) const {
  const Optional<IntelXe2Migrate>& m = migrate_[index(gt)];
  return m.has_value() && m->ready() ? &*m : nullptr;
}

Xe2StackCounters IntelXe2Stack::counters() const {
  auto load = [](const uint32_t& counter) { return __atomic_load_n(&counter, __ATOMIC_RELAXED); };
  Xe2StackCounters out;
  out.gsc_proxy = load(counters_.gsc_proxy);
  out.kcr = load(counters_.kcr);
  out.csc_heci = load(counters_.csc_heci);
  out.display = load(counters_.display);
  out.i2c = load(counters_.i2c);
  out.system_controller = load(counters_.system_controller);
  out.mert = load(counters_.mert);
  out.gunit_misc = load(counters_.gunit_misc);
  out.unknown = load(counters_.unknown);
  out.wedges = load(counters_.wedges);
  out.gt_reset_requests = load(counters_.gt_reset_requests);
  out.client_calls_without_backend = load(counters_.client_calls_without_backend);
  out.eviction_failures = load(counters_.eviction_failures);
  out.restore_failures = load(counters_.restore_failures);
  out.runtime_light = load(counters_.runtime_light);
  out.runtime_d3cold = load(counters_.runtime_d3cold);
  out.eu_stall_streams_closed = load(counters_.eu_stall_streams_closed);
  return out;
}

bool IntelXe2Stack::start(const Xe2PciInfo& pci) {
  if (!parts_.bar0 || !parts_.time || !parts_.allocator) [[unlikely]] return false;
  __atomic_store_n(&wedged_, false, __ATOMIC_RELEASE);
  if (device_.probe(pci)) {
    // 7.1 step 16: the memory manager of local memory (discrete parts that run; survivability mode has none, 15.6), and the kernel's
    // xe backend over it and the submission backend.
    make_memory();
    xe_status_ = 0;
    if (options_.xe_backend && device_.state() == DeviceState::Running) xe_status_ = make_xe_backend();
    // 7.1 steps 17 and 21 for the SoC-level parts (in survivability mode, the ones 15.6 lets run).
    Xe2ServicesParts sp;
    sp.mmio = device_.mmio();
    sp.time = parts_.time;
    sp.wedge = static_cast<IXe2WedgeSink*>(this);
    sp.survivability = device_.survivability();
    sp.identity = &device_.identity();
    Xe2ServicesOptions so;
    so.worker = options_.worker;
    services_.emplace(sp, so);
    if (services_->start()) {
      __atomic_store_n(&services_ptr_, &*services_, __ATOMIC_RELEASE);
    } else {
      services_.reset();   // only for missing parts, which probe() already refused: the device runs without them
    }
    make_eu_stall();
    return true;
  }
  // probe() undid its own steps (its GTs destroyed their migration contexts); what the stack made for them goes too.
  drop_backend();
  return false;
}

void IntelXe2Stack::stop() {
  drop_eu_stall();
  stop_services();
  device_.fini();
  drop_backend();
  // Last: the backend's local-memory objects went with it.
  drop_vram();
  vram_status_ = VramStatus::NotReady;
}

void IntelXe2Stack::drop_vram() {
  if (visible_vram_.has_value()) visible_vram_->shutdown();
  visible_vram_.reset();
  if (vram_.has_value()) vram_->shutdown();
  vram_.reset();
}

void IntelXe2Stack::make_memory() {
  vram_status_ = VramStatus::NotReady;
  if (device_.state() != DeviceState::Running || !device_.discrete()) return;
  const Xe2LocalMemory& local = device_.local_memory();
  const uint64_t page_mask = ~(kVramPageBytes - 1);
  const uint64_t visible = local.cpu_visible_size & page_mask;
  vram_.emplace(*parts_.allocator);
  if (local.small_bar && visible != 0 && visible < local.usable_size) {
    // 9.1, a small BAR: only [tile offset, + BAR 2 size) is reachable by the CPU. Objects that must be mapped by the CPU are placed
    // there (its own allocator), everything else in the rest.
    visible_vram_.emplace(*parts_.allocator);
    vram_status_ = visible_vram_->init_range(local.tile_offset, visible);
    if (vram_status_ == VramStatus::Ok) vram_status_ = vram_->init_range(local.tile_offset + visible, (local.usable_size - visible) & page_mask);
  } else {
    vram_status_ = vram_->init(local);
  }
  if (vram_status_ != VramStatus::Ok) [[unlikely]] {
    drop_vram();
  }
}

// The kernel's xe backend: objects, VMs, binds and exec queues (9, 10) over the submission backend that probe() built, TLB
// invalidations through each GT's GuC (9.4), local memory through the allocators above with the primary GT's migration VM for its
// clears and moves (9.8). It is the stack's local-memory client (15.3) unless the owner set another one.
int32_t IntelXe2Stack::make_xe_backend() {
  IntelXe2Submission* sub = submission();
  IntelXe2Tlb* tlb = device_.tlb();
  if (!sub || !tlb) [[unlikely]] return -intel_mem::err::kNoDev;
  if (device_.discrete() && !vram()) [[unlikely]] return -intel_mem::err::kNoSpc;   // local memory exists but cannot be managed
  vm_tlb_.emplace(*tlb);
  const Xe2Identity& id = device_.identity();
  const Xe2PatIndices pat = pat_indices(id.graphics_version());
  Xe2XeBackendParts p;
  p.identity = &id;
  p.submission = sub;
  p.allocator = parts_.allocator;
  p.time = parts_.time;
  p.tlb = &*vm_tlb_;
  p.processes = parts_.processes;
  p.vram = vram();
  p.visible_vram = visible_vram();
  p.migrate = migrate_[0].has_value() && migrate_[0]->ready() ? &*migrate_[0] : nullptr;
  Xe2XeBackendConfig c;
  c.table_pat_index = pat.uncached;
  c.null_pat_index = pat.write_back;
  c.coherent_walker = device_.page_tables_cached();
  c.flat_ccs = device_.flat_ccs();
  c.vram_all_visible = p.visible_vram == nullptr;
  xe_.emplace(p, c);
  if (options_.worker) (void)xe_->start_worker();   // false: the deferred work runs from poll()
  __atomic_store_n(&xe_ptr_, &*xe_, __ATOMIC_RELEASE);
  IXe2LocalMemoryClient* none = nullptr;
  IXe2LocalMemoryClient* mine = &*xe_;
  (void)__atomic_compare_exchange_n(&memory_client_, &none, mine, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  return 0;
}

void IntelXe2Stack::drop_xe_backend() {
  if (!xe_.has_value()) return;
  IXe2LocalMemoryClient* mine = &*xe_;
  IXe2LocalMemoryClient* none = nullptr;
  (void)__atomic_compare_exchange_n(&memory_client_, &mine, none, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  __atomic_store_n(&xe_ptr_, static_cast<IntelXe2XeBackend*>(nullptr), __ATOMIC_RELEASE);
  xe_.reset();
  vm_tlb_.reset();
}

void IntelXe2Stack::stop_services() {
  // Withdrawn from the interrupt path first; the device's handler is still installed until fini() resets the interrupts, so a MERT or
  // I2C source that arrives now is counted instead.
  __atomic_store_n(&services_ptr_, static_cast<IntelXe2Services*>(nullptr), __ATOMIC_RELEASE);
  if (services_.has_value()) services_->stop();
  services_.reset();
}

// 13.3: sampling exists on every part of the family except in a virtual function (the unit drives the physical function), on the
// primary GT's Xe-cores.
void IntelXe2Stack::make_eu_stall() {
  if (device_.state() != DeviceState::Running) return;
  IntelXe2Gt* gt = device_.gt(Gt::Primary);
  IntelXe2Mmio* mmio = device_.mmio();
  IntelXe2Steering* steering = device_.steering();
  IntelXe2Forcewake* forcewake = device_.forcewake();
  if (!gt || !mmio || !steering || !forcewake) [[unlikely]] return;
  eu_stall_.emplace(*mmio, *steering, *forcewake, *parts_.time, device_.identity(), gt->topology(), false);
  if (!eu_stall_->supported()) {
    eu_stall_.reset();   // no Xe-cores fused in
    return;
  }
  __atomic_store_n(&eu_stall_ptr_, &*eu_stall_, __ATOMIC_RELEASE);
}

void IntelXe2Stack::close_eu_stall() {
  if (IntelXe2EuStall* s = eu_stall(); s && s->is_open()) {
    (void)s->close();   // a handshake time-out (35.11) still closes the stream
    bump(counters_.eu_stall_streams_closed);
  }
}

void IntelXe2Stack::drop_eu_stall() {
  close_eu_stall();
  __atomic_store_n(&eu_stall_ptr_, static_cast<IntelXe2EuStall*>(nullptr), __ATOMIC_RELEASE);
  eu_stall_.reset();
}

void IntelXe2Stack::drop_backend() {
  // The xe backend first: it uses the submission backend (its queues are killed there) and the migration VM. The device calls this
  // with the GTs down, so no context runs on the page tables it frees.
  drop_xe_backend();
  __atomic_store_n(&submission_ptr_, static_cast<IntelXe2Submission*>(nullptr), __ATOMIC_RELEASE);
  submission_.reset();
  for (Optional<IntelXe2Migrate>& m : migrate_) {
    if (m.has_value()) m->shutdown();
  }
  gt_configured_[0] = gt_configured_[1] = false;
}

// 15.3: the GTs and interrupts first, the I2C controller last (suspend step 6); on resume the I2C controller before the interrupts and
// the GTs (resume steps 4 and 5).
bool IntelXe2Stack::suspend() {
  if (device_.state() != DeviceState::Running) [[unlikely]] return device_.suspend();   // WrongState, unchanged
  // Step 4 on discrete parts: local memory does not survive system sleep.
  IXe2LocalMemoryClient* client = __atomic_load_n(&memory_client_, __ATOMIC_ACQUIRE);
  evicted_ = false;
  if (client && device_.discrete()) {
    if (client->evict_local_memory() != 0) [[unlikely]] {
      bump(counters_.eviction_failures);
      // What moved stays valid where it is now; it goes back as at a resume.
      (void)client->restore_local_memory();
      return false;
    }
    evicted_ = true;
  }
  close_eu_stall();
  const bool ok = device_.suspend();
  if (IntelXe2Services* s = services()) s->suspend();
  return ok;
}

bool IntelXe2Stack::resume(bool lost_state) {
  if (device_.state() != DeviceState::Suspended) [[unlikely]] return device_.resume(lost_state);   // WrongState, unchanged
  if (IntelXe2Services* s = services()) s->resume(lost_state);
  if (!device_.resume(lost_state)) [[unlikely]] return false;
  // Step 6: the buffers that were moved out go back into local memory.
  IXe2LocalMemoryClient* client = __atomic_load_n(&memory_client_, __ATOMIC_ACQUIRE);
  if (client && evicted_ && client->restore_local_memory() != 0) [[unlikely]] bump(counters_.restore_failures);
  evicted_ = false;
  return true;
}

Xe2RuntimePath IntelXe2Stack::runtime_suspend() {
  if (device_.state() != DeviceState::Running) [[unlikely]] return Xe2RuntimePath::Refused;
  IXe2LocalMemoryClient* client = __atomic_load_n(&memory_client_, __ATOMIC_ACQUIRE);
  bool d3cold = options_.d3cold_allowed;
  evicted_ = false;
  if (d3cold && device_.discrete() && client) {
    d3cold = client->local_memory_in_use() < options_.d3cold_vram_threshold_bytes;
    if (d3cold && client->evict_local_memory() != 0) [[unlikely]] {
      // Not everything left local memory: the power must stay, so the light path keeps it.
      bump(counters_.eviction_failures);
      (void)client->restore_local_memory();
      d3cold = false;
    }
    evicted_ = d3cold;
  }
  close_eu_stall();
  (void)device_.suspend();   // a GT that did not stop cleanly is suspended all the same (15.3)
  if (IntelXe2Services* s = services()) s->suspend();
  bump(d3cold ? counters_.runtime_d3cold : counters_.runtime_light);
  return d3cold ? Xe2RuntimePath::D3cold : Xe2RuntimePath::Light;
}

bool IntelXe2Stack::state_lost() {
  IntelXe2Ggtt* ggtt = device_.ggtt();
  if (device_.state() != DeviceState::Suspended || !ggtt) return false;
  const uint64_t entry = ggtt->read_entry(0);
  return entry == ~uint64_t{0} || (entry & kGgttPresent) == 0;
}

bool IntelXe2Stack::handle_interrupt() {
  const bool ours = device_.handle_interrupt();
  if (IntelXe2Services* s = services()) s->after_interrupt();
  return ours;
}

void IntelXe2Stack::poll() {
  (void)handle_interrupt();
  if (IntelXe2Services* s = services()) s->pump();
  constexpr Gt kGts[] = {Gt::Primary, Gt::Media};
  for (Gt g : kGts) {
    if (IntelXe2Gt* gt = device_.gt(g)) gt->pump();
  }
  if (IntelXe2Submission* s = submission()) s->poll();
  if (!options_.worker) {
    if (IntelXe2XeBackend* xe = xe_backend()) xe->poll();
  }
}

// --- building the backend

bool IntelXe2Stack::prepare(Gt gt) {
  IntelXe2Gt* g = device_.gt(gt);
  if (!g || !device_.steering() || !device_.uc_ggtt()) [[unlikely]] return false;
  if (!submission_.has_value()) {
    Xe2SubmissionParts sp;
    sp.identity = &device_.identity();
    sp.ggtt = device_.uc_ggtt();
    sp.time = parts_.time;
    sp.allocator = parts_.allocator;
    sp.host = static_cast<IXe2SubmissionHost*>(this);
    sp.steering = device_.steering();
    // The VMs are built at each GT's create_migration, after this: the pointers name the stack's storage, ready or not.
    sp.migrate[0] = migrate_[0].has_value() ? &*migrate_[0] : nullptr;
    sp.migrate[1] = migrate_[1].has_value() ? &*migrate_[1] : nullptr;
    Xe2SubmissionConfig config;
    config.job_timeout_us = options_.job_timeout_us;
    config.migrate_table_pat_index = pat_indices(device_.identity().graphics_version()).uncached;
    submission_.emplace(sp, config);
    if (options_.worker) (void)submission_->start_worker();   // false: completions from poll() and the waits
    __atomic_store_n(&submission_ptr_, &*submission_, __ATOMIC_RELEASE);
  }
  if (!gt_configured_[index(gt)]) {
    const Xe2GtWorkarounds wa = gt_workarounds(device_.identity(), gt);
    const intel_uc::UcGuc* guc = g->guc();
    const intel_uc::UcVersion v = guc ? guc->guc_firmware().submission_version() : intel_uc::UcVersion{};
    const bool indirect = indirect_ring_state_usable(device_.identity(), gt, wa.guc_flag_900e_14025515070, v.major, v.minor);
    submission_->set_gt_config(gt, g->engine_mask(), indirect, g->thread_group_preemption());
    gt_configured_[index(gt)] = true;
  }
  return true;
}

// 9.8: the private VM of the GT's migration context, from the probed memory (7.1 step 16) and the indices of 9.5 and 9.6.
bool IntelXe2Stack::build_migrate(Gt gt) {
  IntelXe2Gt* g = device_.gt(gt);
  if (!g) [[unlikely]] return false;
  Optional<IntelXe2Migrate>& m = migrate_[index(gt)];
  if (!m.has_value()) [[unlikely]] return false;
  if (m->ready()) return true;
  const Xe2Identity& id = device_.identity();
  const Xe2PatIndices pat = pat_indices(id.graphics_version());
  Xe2MigrateConfig c;
  c.graphics_version = id.graphics_version();
  c.discrete = id.properties().discrete;
  c.local_memory_bytes = c.discrete ? (device_.local_memory().usable_size & ~uint64_t{4095}) : 0;
  c.flat_ccs = device_.flat_ccs();
  c.va_bits = id.properties().va_bits;
  c.uncached_pat_index = pat.uncached;
  c.write_back_pat_index = pat.write_back;
  c.local_pat_index = pat.uncached;
  c.system_pat_index = pat.write_back;
  c.mocs = mocs_indices(id.platform).uncached;
  c.coherent_walker = device_.page_tables_cached();
  // The primary GT's VM carries the batch slots of the kernel xe backend's clear and move jobs.
  c.batch_slots = gt == Gt::Primary && options_.xe_backend ? options_.migrate_batch_slots : 0;
  return m->initialize(c) == PtStatus::Ok;
}

// --- IXe2GtClient

bool IntelXe2Stack::record_golden_contexts(Gt gt, intel_uc::UcAds& ads) {
  if (!prepare(gt)) [[unlikely]] return false;
  return submission_->record_golden_contexts(gt, ads);
}

bool IntelXe2Stack::create_migration(Gt gt) {
  if (!prepare(gt)) [[unlikely]] return false;
  IntelXe2Gt* g = device_.gt(gt);
  bool has_copy = false;
  for (const Xe2Engine& e : engines()) has_copy = has_copy || (e.gt == gt && e.engine_class == EngineClass::Copy && g && (g->engine_mask() & engine_bit(e.id)) != 0);
  if (has_copy && !build_migrate(gt)) [[unlikely]] return false;
  return submission_->create_migration(gt);
}

void IntelXe2Stack::destroy_migration(Gt gt) {
  if (IntelXe2Submission* s = submission()) s->destroy_migration(gt);
  Optional<IntelXe2Migrate>& m = migrate_[index(gt)];
  if (m.has_value()) m->shutdown();
}

void IntelXe2Stack::stop_scheduling(Gt gt) {
  if (IntelXe2Submission* s = submission()) return s->stop_scheduling(gt);
  bump(counters_.client_calls_without_backend);
}

void IntelXe2Stack::guc_restarted(Gt gt) {
  if (IntelXe2Submission* s = submission()) return s->guc_restarted(gt);
  bump(counters_.client_calls_without_backend);
}

void IntelXe2Stack::wedged(Gt gt) {
  if (IntelXe2Submission* s = submission()) return s->wedged(gt);
  bump(counters_.client_calls_without_backend);
}

bool IntelXe2Stack::on_guc_event(Gt gt, uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  IntelXe2Submission* s = submission();
  return s != nullptr && s->on_guc_event(gt, action, data0, payload);
}

bool IntelXe2Stack::on_fast_request_failed(Gt gt, uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) {
  IntelXe2Submission* s = submission();
  return s != nullptr && s->on_fast_request_failed(gt, fence, action, error, hint);
}

// --- IXe2SubmissionHost

intel_uc::UcCtChannel* IntelXe2Stack::guc_ct(Gt gt) {
  // The channel exists with the GuC; it refuses to send while it is not enabled (before the load, after a stop).
  IntelXe2Gt* g = device_.gt(gt);
  intel_uc::UcGuc* guc = g ? g->guc() : nullptr;
  return guc ? &guc->ct() : nullptr;
}

bool IntelXe2Stack::xe_facts_inputs(uint64_t system_memory_bytes, bool observation, Xe2XeFactsInputs* out) {
  if (out == nullptr || !running()) [[unlikely]] return false;
  IntelXe2Gt* primary = device_.gt(Gt::Primary);
  if (primary == nullptr || primary->state() != GtState::Running) [[unlikely]] return false;
  Xe2XeFactsInputs in;
  in.identity = device_.identity();
  in.primary.topology = &primary->topology();
  in.primary.clock = primary->clock();
  in.primary.exposed_compute = primary->ccs_mode().ok ? primary->ccs_mode().exposed : 0u;
  IntelXe2Gt* media = device_.gt(Gt::Media);
  if (media != nullptr && media->state() == GtState::Running) {
    in.media.topology = &media->topology();
    in.media.clock = media->clock();
  }
  in.system_memory_bytes = system_memory_bytes;
  in.local = device_.discrete() ? &device_.local_memory() : nullptr;
  in.guc_submission = submission() != nullptr;
  if (in.guc_submission) {
    const intel_uc::UcVersion v = guc_submission_version(Gt::Primary);
    in.guc_major = v.major;
    in.guc_minor = v.minor;
    in.guc_patch = v.patch;
  }
  const intel_uc::UcGuc* guc = primary->guc();
  if (guc != nullptr) in.hwconfig = guc->hwconfig().table();
  in.observation = observation;
  *out = in;
  return true;
}

intel_uc::UcVersion IntelXe2Stack::guc_submission_version(Gt gt) {
  IntelXe2Gt* g = device_.gt(gt);
  const intel_uc::UcGuc* guc = g ? g->guc() : nullptr;
  return guc ? guc->guc_firmware().submission_version() : intel_uc::UcVersion{};
}

uint64_t IntelXe2Stack::guc_ggtt_floor(Gt gt) {
  IntelXe2Gt* g = device_.gt(gt);
  const intel_uc::UcGuc* guc = g ? g->guc() : nullptr;
  return guc ? guc->wopcm().ggtt_floor() : 0;
}

bool IntelXe2Stack::workaround_target(Gt gt, Xe2WaTarget* out) {
  IntelXe2Gt* g = device_.gt(gt);
  if (!g || !out) [[unlikely]] return false;
  out->identity = &device_.identity();
  out->gt = gt;
  out->engines = g->engine_mask();
  out->flat_ccs = device_.flat_ccs();
  out->discontiguous_dss = discontiguous_dss_groups(g->topology(), g->steer_targets().dss_per_group);
  return true;
}

void IntelXe2Stack::request_gt_reset(Gt gt) {
  bump(counters_.gt_reset_requests);
  if (IntelXe2Gt* g = device_.gt(gt)) g->request_reset();
}

// --- IXe2InterruptSink (interrupt context)

void IntelXe2Stack::engine_interrupt(EngineId engine, uint16_t bits) {
  if (IntelXe2Submission* s = submission()) s->engine_interrupt(engine, bits);
}

// The device routes the GuC and hardware-error sources itself and never calls these two.
void IntelXe2Stack::guc_interrupt(Gt, uint16_t) {}
void IntelXe2Stack::hardware_error(uint32_t) {}

void IntelXe2Stack::other_interrupt(Xe2IrqOther source, uint16_t) {
  bump(source == Xe2IrqOther::GscProxy ? counters_.gsc_proxy : counters_.kcr);
}

void IntelXe2Stack::tile0_interrupt(Xe2Tile0Source source) {
  switch (source) {
    case Xe2Tile0Source::CscHeci: return bump(counters_.csc_heci);
    case Xe2Tile0Source::Display: return bump(counters_.display);
    case Xe2Tile0Source::I2c: {
      IntelXe2Services* s = services();
      if (s == nullptr || !s->i2c_interrupt()) bump(counters_.i2c);
      return;
    }
    case Xe2Tile0Source::SystemController: return bump(counters_.system_controller);
    case Xe2Tile0Source::Mert: {
      IntelXe2Services* s = services();
      if (s == nullptr || !s->mert_interrupt()) bump(counters_.mert);
      return;
    }
  }
}

void IntelXe2Stack::gunit_misc_interrupt(uint32_t) { bump(counters_.gunit_misc); }

void IntelXe2Stack::unknown_identity(uint32_t, uint32_t) { bump(counters_.unknown); }

// --- IXe2WedgeSink

void IntelXe2Stack::declare_wedged(WedgeRecovery recovery) {
  __atomic_store_n(&wedge_recovery_, static_cast<uint8_t>(recovery), __ATOMIC_RELEASE);
  __atomic_store_n(&wedged_, true, __ATOMIC_RELEASE);
  bump(counters_.wedges);
  if (parts_.wedge) parts_.wedge->declare_wedged(recovery);
}

}  // namespace hardware::intel_xe2
