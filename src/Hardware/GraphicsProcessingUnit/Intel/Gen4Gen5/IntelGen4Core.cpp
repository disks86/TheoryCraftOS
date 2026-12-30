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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Setup.hpp"

namespace hardware::intel_gen4 {

namespace {

intel_mem::IntelMemForcewake::Config forcewake_config(const intel_mem::IntelMemDevice& device) {
  intel_mem::IntelMemForcewake::Config c;
  c.device = device;
  return c;
}

intel_mem::ResetConfig reset_config(const IntelGen4CoreConfig& config, bool video) {
  intel_mem::ResetConfig c;
  c.engines.render = 1;
  c.engines.video = video ? 1 : 0;
  c.device_config = config.device_config;
  return c;
}

constexpr uint64_t kPage = 4096;
constexpr uint32_t kLibraryLowPages = 2;   // GGTT pages 0 and 1, which IntelMemGgtt reserves for itself
constexpr Engine kAllEngines[] = {Engine::Render, Engine::Video};

}  // namespace

const char* core_step_name(CoreStep step) {
  switch (step) {
    case CoreStep::None: return "none";
    case CoreStep::Config: return "configuration";
    case CoreStep::FlushPage: return "chipset flush page";
    case CoreStep::FirmwareMemory: return "firmware memory layout";
    case CoreStep::Buffers: return "driver buffers";
    case CoreStep::Gt: return "GT bring-up";
    case CoreStep::StolenHole: return "stolen reserved area";
    case CoreStep::Resume: return "resume";
    case CoreStep::Running: return "running";
  }
  return "?";
}

UniquePointer<IntelGen4Core> IntelGen4Core::create(const IntelGen4CoreConfig& config) {
  const bool complete = config.row && config.bar0 && config.bridge && config.device_config && config.allocator && config.time;
  if (!complete) [[unlikely]] return UniquePointer<IntelGen4Core>();
  return UniquePointer<IntelGen4Core>::make(*config.allocator, config);
}

// `config` has been checked by create().
IntelGen4Core::IntelGen4Core(const IntelGen4CoreConfig& config)
    : config_(config),
      group_(config.row->group),
      device_(mem_device(*config.row, config.revision, config.vtd_active)),
      features_(intel_gen4::features(config.row->group, config.row->mobile)),
      forcewake_(*config.bar0, *config.time, forcewake_config(device_)),
      uncore_(*config.bar0, *config.time, forcewake_, device_),
      mmio_(uncore_),
      flush_(uncore_, *config.time),
      tlb_(uncore_, nullptr, &flush_),
      fences_(uncore_),
      interrupts_(mmio_, group_, config.row->mobile),
      energy_(mmio_, group_, config.row->mobile),
      drps_(mmio_, interrupts_, &energy_, group_, config.row->mobile),
      mem_reset_(uncore_, reset_config(config, features_.video_ring)),
      reset_(mmio_, group_, mem_reset_, interrupts_),
      render_(mmio_, group_, Engine::Render),
      video_(mmio_, group_, Engine::Video),
      render_sub_(mmio_, render_, gen_index(group_)),
      video_sub_(mmio_, video_, gen_index(group_)),
      deferred_(*config.allocator) {}

IntelGen4Core::~IntelGen4Core() { stop(); }

MemStatus IntelGen4Core::fail(CoreStep step, MemStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  gt_failed_step_ = gt_ ? gt_->failed_step() : intel_mem::GtStep::None;
  release_memory();
  state_ = State::Stopped;
  return status;
}

// Every GGTT range back to scratch before its memory goes; then the memory, the GGTT and the GT object.
void IntelGen4Core::release_memory() {
  if (ggtt_ && ggtt_->ready()) {
    for (DeferredRelease& d : deferred_) (void)ggtt_->release(d.gpu);   // the GPU is stopped: the entries go, then the pages below
    if (user_end_ != 0) (void)ggtt_->release(user_start_);
    for (uint32_t i = 0; i < kEngines; ++i) {
      if (ring_ggtt_[i] != 0) (void)ggtt_->release(ring_ggtt_[i]);
      if (status_ggtt_[i] != 0) (void)ggtt_->release(status_ggtt_[i]);
    }
    if (pipe_scratch_ggtt_ != 0) (void)ggtt_->release(pipe_scratch_ggtt_);
  }
  for (uint32_t i = 0; i < kEngines; ++i) {
    ring_ggtt_[i] = status_ggtt_[i] = status_address_[i] = 0;
    memory_[i].ring.release();
    memory_[i].status.release();
  }
  pipe_scratch_ggtt_ = 0;
  user_start_ = user_end_ = 0;
  deferred_.clear();
  pipe_scratch_.release();
  gt_.reset();
  ggtt_.reset();
  gtt_window_.reset();
  scratch_.release();
  engines_prepared_ = engines_started_ = false;
}

bool IntelGen4Core::sanitize_allowed() const {
  // 7.1 step 7: on 965G/965GM the reset takes the display with it; without a display side to save it, the boot display is kept instead.
  return config_.sanitize_reset && (!is_gen4(group_) || config_.display_reset != nullptr);
}

MemStatus IntelGen4Core::start() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Stopped) [[unlikely]] return MemStatus::Busy;
  failed_step_ = CoreStep::None;
  failed_status_ = MemStatus::Ok;
  gt_failed_step_ = intel_mem::GtStep::None;
  sanitized_ = false;
  last_reset_ = ResetResult{};

  // 1: BAR 0 and the GTT size (965: PGTBL_CTL; G4X/ILK: GMCH_CTRL).
  const Bar0Layout layout = bar0_layout(group_);
  driver::IRegisterSpace& bar0 = *config_.bar0;
  if (bar0.length() < layout.register_bytes) [[unlikely]] return fail(CoreStep::Config, MemStatus::BadArgument);
  const uint16_t control = config_.bridge->read16(reg::kBridgeGmchCtrl);
  const uint32_t pgtbl = mmio_.read32(reg::kPgtblCtl);
  if (control == 0xFFFFu || pgtbl == 0xFFFFFFFFu) [[unlikely]] return fail(CoreStep::Config, MemStatus::Dead);
  uint64_t gtt_bytes = 0;
  MemStatus status = intel_mem::decode_gtt_size(device_, control, pgtbl, config_.aperture_bytes, &gtt_bytes);
  if (status != MemStatus::Ok) [[unlikely]] return fail(CoreStep::Config, status);
  if (!bar0_size_usable(group_, bar0.length(), gtt_bytes) || config_.aperture_bytes == 0) [[unlikely]]
    return fail(CoreStep::Config, MemStatus::BadArgument);

  // 3: the chipset flush page.
  uint64_t page = 0;
  status = flush_.setup(*config_.bridge, config_.free_bus_page, &page);
  if (status != MemStatus::Ok) [[unlikely]] return fail(CoreStep::FlushPage, status);
  driver::IRegisterSpace* flush_page = config_.flush_mapper ? config_.flush_mapper->map_flush_page(page) : nullptr;
  if (!flush_page || flush_page->length() < 4) [[unlikely]] return fail(CoreStep::FlushPage, MemStatus::NotReady);
  flush_.attach(*flush_page);

  // 1 (continued): the firmware's stolen memory and its mappings into it, which the GGTT fill keeps.
  StolenRange firmware;
  status = firmware_stolen_range(device_, *config_.bridge, *config_.device_config, &firmware);
  if (status != MemStatus::Ok) [[unlikely]] return fail(CoreStep::FirmwareMemory, status);
  gtt_window_.emplace(bar0, layout.gtt_offset, gtt_bytes);
  const uint64_t entries = gtt_bytes / 4;
  const uint64_t mappable = config_.aperture_bytes / kPage;
  find_firmware_mappings(gtt_window_.value(), entries < mappable ? entries : mappable, firmware, &preserve_start_, &preserve_bytes_);

  // Driver buffers that the GGTT needs before it exists.
  if (!scratch_.allocate(*config_.allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]]
    return fail(CoreStep::Buffers, MemStatus::OutOfMemory);
  ggtt_ = UniquePointer<intel_mem::IntelMemGgtt>::make(*config_.allocator, gtt_window_.value(), uncore_, tlb_, *config_.allocator);
  if (!ggtt_) [[unlikely]] return fail(CoreStep::Buffers, MemStatus::OutOfMemory);

  intel_mem::IntelMemGtParts parts;
  parts.uncore = &uncore_;
  parts.ggtt = ggtt_.get();
  parts.fences = &fences_;
  // No library reset or interrupts: 15.1 and section 14 are this unit's (IntelGen4Reset, IntelGen4Interrupts), run from the hooks.
  gt_.emplace(device_, parts, hooks());
  intel_mem::IntelMemGtConfig gt;
  gt.stolen.bridge = config_.bridge;
  gt.stolen.device = config_.device_config;
  gt.stolen.aperture_bytes = config_.aperture_bytes;
  gt.ggtt.mappable_bytes = config_.aperture_bytes;
  gt.ggtt.scratch_bus = scratch_.bus();
  // The library keeps the first two GGTT pages for itself and cannot preserve them; a firmware framebuffer that starts there (the usual
  // case: GGTT 0) is preserved from page 2 on by the library, and its first entries are written back below once the fill is done.
  uint32_t low_entries[kLibraryLowPages] = {};
  uint32_t low_count = 0;
  uint64_t library_start = preserve_start_, library_bytes = preserve_bytes_;
  if (preserve_bytes_ != 0 && preserve_start_ < kLibraryLowPages * kPage) {
    const uint64_t end = preserve_start_ + preserve_bytes_;
    for (uint64_t a = preserve_start_; a < end && a < kLibraryLowPages * kPage; a += kPage)
      low_entries[low_count++] = gtt_window_->read32((a / kPage) * 4);
    library_start = kLibraryLowPages * kPage;
    library_bytes = end > library_start ? end - library_start : 0;
  }
  gt.ggtt.preserve_start = library_bytes != 0 ? library_start : 0;
  gt.ggtt.preserve_bytes = library_bytes;
  gt.bridge = config_.bridge;
  gt.engines.render = 1;
  gt.engines.video = features_.video_ring ? 1 : 0;
  gt.keep_firmware_framebuffer = true;
  status = gt_->initialize(gt);
  if (status != MemStatus::Ok) [[unlikely]] return fail(CoreStep::Gt, status);
  if (low_count != 0) {
    const uint64_t first = preserve_start_ / kPage;
    for (uint32_t i = 0; i < low_count; ++i) gtt_window_->write32((first + i) * 4, low_entries[i]);
    (void)gtt_window_->read32((first + low_count - 1) * 4);   // posting read
    status = tlb_.invalidate_ggtt(false, false);
    if (status != MemStatus::Ok) [[unlikely]] {
      (void)gt_->stop();
      return fail(CoreStep::Gt, status);
    }
  }

  stolen_ = gt_->stolen();
  status = apply_ironlake_stolen_hole(mmio_, group_, &stolen_);
  if (status != MemStatus::Ok) [[unlikely]] {
    (void)gt_->stop();
    return fail(CoreStep::StolenHole, status);
  }
  state_ = State::Running;
  failed_step_ = CoreStep::None;
  return MemStatus::Ok;
}

void IntelGen4Core::stop() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Running && gt_) (void)gt_->stop();
  release_memory();
  state_ = State::Stopped;
}

// ---------------------------------------------------------------- the GT's hooks (called inside gt_->initialize / resume)

MemStatus IntelGen4Core::load_firmware(bool) { return MemStatus::Ok; }   // section 8: no firmware on these chips
void IntelGen4Core::unload_firmware() {}

MemStatus IntelGen4Core::bind(const driver::DmaBuffer& buffer, intel_mem::CacheLevel cache, uint64_t* address) {
  *address = 0;
  intel_mem::GgttPlacement placement;
  uint64_t at = 0;
  MemStatus status = ggtt_->allocate(buffer.size(), placement, &at);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = ggtt_->bind_contiguous(at, buffer.bus(), buffer.size(), cache);
  if (status != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_->release(at);
    return status;
  }
  *address = at;
  return MemStatus::Ok;
}

// The ring and status page of each engine and the PIPE_CONTROL scratch buffer (9.5, 10.4), once per start().
MemStatus IntelGen4Core::prepare_engines() {
  allocators::IAllocator& allocator = *config_.allocator;
  const uint32_t ring_bytes = config_.ring_bytes;
  if (ring_bytes < kPage || ring_bytes > (2u << 20) || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!pipe_scratch_.allocate(allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  MemStatus status = bind(pipe_scratch_, gtt_cache_level(group_, false), &pipe_scratch_ggtt_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  const bool physical_status = features_.physical_status_page;
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    const uint32_t i = index(engine);
    EngineMemory& m = memory_[i];
    // 9.1: 36-bit physical addresses; the 965's status page a single DMA page below 64 GiB. Below 4 GiB satisfies both.
    if (!m.ring.allocate(allocator, ring_bytes, kPage, driver::DmaZone::Below4G) ||
        !m.status.allocate(allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]]
      return MemStatus::OutOfMemory;
    status = bind(m.ring, gtt_cache_level(group_, false), &ring_ggtt_[i]);
    if (status != MemStatus::Ok) [[unlikely]] return status;
    if (physical_status) {
      status_address_[i] = m.status.bus();
    } else {
      // G4X/ILK: a GGTT page; snooped, so the CPU reads the GPU's stores without invalidating (9.1).
      status = bind(m.status, gtt_cache_level(group_, true), &status_ggtt_[i]);
      if (status != MemStatus::Ok) [[unlikely]] return status;
      status_address_[i] = status_ggtt_[i];
    }
    IntelGen4Submission& sub = submission(engine);
    status = sub.init(m.ring.view().cast<uint32_t>(), ring_ggtt_[i], m.status.view().cast<uint32_t>(), status_address_[i], device_);
    if (status != MemStatus::Ok) [[unlikely]] return status;
    sub.set_chipset_flush(&flush_);
    sub.set_status_invalidate(physical_status);
  }
  engines_prepared_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen4Core::start_engines(bool resume) {
  if (!resume) {
    // 7.2 step 1: the PGTBL_CTL value for resume, as the GTT step left it.
    const uint32_t pgtbl = mmio_.read32(reg::kPgtblCtl);
    if (pgtbl == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    kept_pgtbl_ = intel_gen4::kept_pgtbl_ctl(group_, pgtbl);
    // 7.1 step 4.
    const MemStatus swizzle = detect_swizzle(mmio_, group_, config_.row->mobile, &swizzle_);
    if (swizzle != MemStatus::Ok) [[unlikely]] return swizzle;
  }
  // Steps 5 and 6 (7.6 steps 3 and 4 on resume).
  MemStatus status = interrupts_.reset();
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = apply_clock_gating(mmio_, group_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = program_swizzle_bit(mmio_, group_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  // Step 7.
  if (!resume && sanitize_allowed()) {
    IntelGen4Engine* engines[kEngines] = {&render_, features_.video_ring ? &video_ : nullptr};
    status = reset_.reset(ArrayView<IntelGen4Engine* const>(engines, features_.video_ring ? 2 : 1), config_.display_reset, &last_reset_);
    if (status != MemStatus::Ok) [[unlikely]] return status;
    sanitized_ = true;
  }
  // Step 8.
  if (!engines_prepared_) {
    status = prepare_engines();
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  engines_started_ = true;   // from here on stop_engines() has something to stop
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    status = submission(engine).start(false);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen4Core::enable_interrupts() { return interrupts_.enable(config_.display_interrupt_bits, config_.display_interrupts); }

MemStatus IntelGen4Core::apply_workarounds(bool) {
  // 7.1 step 9, then step 10 (the GT has no interrupt part of its own here), then the Ironlake power management.
  MemStatus status = intel_gen4::apply_workarounds(mmio_, group_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = enable_interrupts();
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return start_power();
}

// 15.4 then 15.3 (DRPS takes the energy monitor's first samples at its step 11). Rendering depends on neither, so only a dead device
// stops the bring-up; any other failure is kept in power_status_ and the part stays off.
MemStatus IntelGen4Core::start_power() {
  power_status_ = MemStatus::Ok;
  if (group_ != Group::Ironlake) return MemStatus::Ok;
  MemStatus status = energy_.initialize();
  if (status == MemStatus::Dead) [[unlikely]] return status;
  if (status != MemStatus::Ok) [[unlikely]] power_status_ = status;
  if (!drps_.supported()) return MemStatus::Ok;
  bool step9_timeout = false;
  status = drps_.enable(&step9_timeout);
  if (status == MemStatus::Dead) [[unlikely]] return status;
  if (status != MemStatus::Ok) [[unlikely]] power_status_ = status;
  return MemStatus::Ok;
}

// 7.1 step 11 is "if contexts are used": this unit does not use logical contexts (10.5), so there is no default image to load.
MemStatus IntelGen4Core::create_golden_contexts() { return MemStatus::Ok; }

void IntelGen4Core::stop_engines() {
  (void)drps_.disable();       // 15.3: undone before suspend (and before the interrupts it uses go)
  __atomic_store_n(&pcu_pending_, false, __ATOMIC_RELEASE);
  (void)interrupts_.reset();   // best effort: the device may be why the bring-up failed
  if (!engines_started_) return;
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    bool idle_timeout = false;
    (void)(engine == Engine::Render ? render_ : video_).stop(false, &idle_timeout);
  }
  engines_started_ = false;
}

// ---------------------------------------------------------------- suspend and resume (7.6)

MemStatus IntelGen4Core::suspend() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  const MemStatus waited = wait_idle_locked(kSuspendWaitUs);
  if (waited != MemStatus::Ok) [[unlikely]] return waited;
  const MemStatus status = gt_->suspend();   // rings stopped, interrupts reset (stop_engines)
  state_ = State::Suspended;
  return status;
}

MemStatus IntelGen4Core::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Suspended) [[unlikely]] return MemStatus::NotReady;
  // 7.6 step 1 and the error clearing of step 2; the GT then rewrites the GTT, flushes and restores the fences.
  MemStatus status = resume_gtt_enable(mmio_, group_, kept_pgtbl_);
  if (status == MemStatus::Ok) {
    uint32_t stuck = 0;
    status = reset_.clear_errors(&stuck);
  }
  if (status != MemStatus::Ok) [[unlikely]] return fail(CoreStep::Resume, status);
  status = gt_->resume();
  if (status != MemStatus::Ok) [[unlikely]] return fail(CoreStep::Gt, status);
  state_ = State::Running;
  retry_deferred_locked();   // what waited for the suspend to end
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- submission

MemStatus IntelGen4Core::submit_batch(Engine engine, uint32_t batch, intel_mem::BatchMode mode, uint32_t* sequence) {
  return submit_tagged(engine, batch, mode, 0, sequence);
}

MemStatus IntelGen4Core::submit_tagged(Engine engine, uint32_t batch, intel_mem::BatchMode mode, uint32_t tag, uint32_t* sequence) {
  *sequence = 0;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  if (!has(engine)) [[unlikely]] return MemStatus::Unsupported;
  Request request;
  request.engine = engine;
  request.scratch = engine == Engine::Render ? static_cast<uint32_t>(pipe_scratch_ggtt_) : 0;
  request.batch = batch;
  request.mode = mode;
  return submission(engine).submit(request, tag, sequence);
}

bool IntelGen4Core::abandoned(Engine engine, uint32_t sequence) const { return has(engine) && submission(engine).failed(sequence); }

MemStatus IntelGen4Core::ring_space(Engine engine, uint32_t* free_bytes, uint32_t* outstanding) {
  *free_bytes = 0;
  *outstanding = 0;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  if (!has(engine)) [[unlikely]] return MemStatus::Unsupported;
  IntelGen4Submission& sub = submission(engine);
  sub.retire();
  *free_bytes = sub.ring().space();
  *outstanding = sub.outstanding();
  return MemStatus::Ok;
}

IntelGen4Core::RecoveryRecord IntelGen4Core::last_recovery() const {
  kernel::ScopedMutex lock(mutex_);
  return recovery_;
}

MemStatus IntelGen4Core::wait(Engine engine, uint32_t sequence, uint64_t timeout_us, bool* failed) {
  *failed = false;
  if (!has(engine)) [[unlikely]] return MemStatus::Unsupported;
  return submission(engine).wait(sequence, timeout_us, &interrupts_, this, failed);
}

bool IntelGen4Core::passed(Engine engine, uint32_t sequence) const { return has(engine) && submission(engine).passed(sequence); }

MemStatus IntelGen4Core::check_hang(bool* recovered) {
  *recovered = false;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  bool hung[kEngines] = {};
  bool any = false;
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    HangVerdict verdict = HangVerdict::Idle;
    const MemStatus status = submission(engine).check_hang(&verdict);
    if (status != MemStatus::Ok) [[unlikely]] return status;
    if (verdict != HangVerdict::Hung) continue;
    if (!any) last_capture_ = (engine == Engine::Render ? render_ : video_).capture();
    hung[index(engine)] = true;
    any = true;
  }
  if (!any) {
    retry_deferred_locked();
    return MemStatus::Ok;
  }
  const MemStatus status = recover_locked(hung);
  *recovered = status == MemStatus::Ok;
  return status;
}

MemStatus IntelGen4Core::recover() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  last_capture_ = render_.capture();
  const bool hung[kEngines] = {true, false};
  return recover_locked(hung);
}

MemStatus IntelGen4Core::recover_locked(const bool (&hung)[kEngines]) {
  ++recoveries_;
  recovery_ = RecoveryRecord{};
  recovery_.count = recoveries_;
  for (uint32_t i = 0; i < kEngines; ++i) recovery_.hung[i] = hung[i];
  const MemStatus status = recover_steps();
  recovery_.status = status;
  return status;
}

MemStatus IntelGen4Core::recover_steps() {
  IntelGen4Engine* engines[kEngines] = {&render_, features_.video_ring ? &video_ : nullptr};
  MemStatus status = reset_.reset(ArrayView<IntelGen4Engine* const>(engines, features_.video_ring ? 2 : 1), config_.display_reset, &last_reset_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  // 10.6: the rings again (7.3, reset path) past their oldest outstanding request, which is abandoned (failed). A reset takes both rings,
  // so an outstanding request on the ring that did not hang is abandoned as well.
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    status = submission(engine).recover(&recovery_.result[index(engine)]);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  status = intel_gen4::apply_workarounds(mmio_, group_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = program_swizzle_bit(mmio_, group_);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return enable_interrupts();
}

// ---------------------------------------------------------------- GGTT objects

MemStatus IntelGen4Core::map(ArrayView<const uint64_t> pages, bool snooped, bool mappable, uint64_t* gpu_address) {
  *gpu_address = 0;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  if (pages.size() == 0) [[unlikely]] return MemStatus::BadArgument;
  retry_deferred_locked();
  intel_mem::GgttPlacement placement;
  placement.mappable = mappable;
  uint64_t at = 0;
  MemStatus status = ggtt_->allocate(pages.size() * kPage, placement, &at);
  if (status != MemStatus::Ok) return status;   // NoSpace is ordinary
  status = ggtt_->bind(at, pages, gtt_cache_level(group_, snooped));
  if (status != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_->release(at);
    return status;
  }
  *gpu_address = at;
  return MemStatus::Ok;
}

MemStatus IntelGen4Core::unmap(uint64_t gpu_address) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  return unmap_locked(gpu_address);
}

// Under mutex_, while running.
MemStatus IntelGen4Core::unmap_locked(uint64_t gpu_address) {
  if (quirk_applies(kQuirkIdleBeforeGttRemoval, group_, config_.row->mobile, config_.vtd_active)) {
    const MemStatus waited = wait_idle_locked(kSuspendWaitUs);   // quirk 23: the entries stay while the GPU is busy
    if (waited != MemStatus::Ok) [[unlikely]] return waited;
  }
  return ggtt_->release(gpu_address);
}

MemStatus IntelGen4Core::unmap_release(uint64_t gpu_address, driver::DmaBuffer&& pages) {
  driver::DmaBuffer taken(static_cast<driver::DmaBuffer&&>(pages));
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Stopped || !ggtt_) return MemStatus::Ok;   // the GGTT went with stop(): no entry points at the pages
  MemStatus status = MemStatus::NotReady;                         // suspended: the shadow keeps the entries, resume restores them
  if (state_ == State::Running) {
    retry_deferred_locked();
    status = unmap_locked(gpu_address);
    if (status == MemStatus::Ok || status == MemStatus::BadArgument) return status;   // gone, or never ours: `taken` is freed
  }
  DeferredRelease* kept = deferred_.emplace_back();
  if (kept == nullptr) [[unlikely]] {
    // No room to remember it: the entries go back to scratch now (what unbind_user does on a timeout) so that freeing the pages
    // cannot leave an entry pointing at them; the address range itself stays allocated, since releasing it is what had to wait.
    (void)ggtt_->unbind(gpu_address, taken.size());
    __atomic_add_fetch(&user_unbind_timeouts_, 1, __ATOMIC_RELAXED);
    return status;
  }
  kept->gpu = gpu_address;
  kept->pages = static_cast<driver::DmaBuffer&&>(taken);
  return status;
}

uint64_t IntelGen4Core::deferred_releases() const {
  kernel::ScopedMutex lock(mutex_);
  return deferred_.count();
}

// Every ring has retired all it was given (no wait). Under mutex_.
bool IntelGen4Core::rings_idle_locked() {
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    IntelGen4Submission& sub = submission(engine);
    sub.retire();
    if (sub.outstanding() != 0) return false;
  }
  return true;
}

// The kept ranges released once the GPU is idle (quirk 23 then needs no wait), their pages freed. Under mutex_, while running.
void IntelGen4Core::retry_deferred_locked() {
  if (deferred_.count() == 0 || !rings_idle_locked()) return;
  for (uint64_t i = deferred_.count(); i-- > 0;) {
    const MemStatus status = ggtt_->release(deferred_[i].gpu);
    if (status == MemStatus::Ok || status == MemStatus::BadArgument) (void)deferred_.remove_at(i);
  }
}

// ---------------------------------------------------------------- the i915 user range (17)

MemStatus IntelGen4Core::reserve_user_range(uint64_t* start, uint64_t* end, uint64_t* mappable_end) {
  *start = *end = *mappable_end = 0;
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  if (user_end_ != 0) [[unlikely]] return MemStatus::Busy;
  // The largest range the allocator can still give, found by bisection on the page count (each probe given back at once).
  const intel_mem::GgttPlacement placement;
  uint64_t low = 0, high = ggtt_->address_space() / kPage;   // `low` pages fit; more than `high` do not
  while (low < high) {
    const uint64_t mid = low + (high - low + 1) / 2;
    uint64_t at = 0;
    if (ggtt_->allocate(mid * kPage, placement, &at) == MemStatus::Ok) {
      (void)ggtt_->release(at);
      low = mid;
    } else {
      high = mid - 1;
    }
  }
  const uint64_t largest = low * kPage;
  if (largest < kKernelReserveBytes + kMinUserBytes) [[unlikely]] return MemStatus::NoSpace;
  const uint64_t bytes = largest - kKernelReserveBytes;
  uint64_t at = 0;
  const MemStatus status = ggtt_->allocate(bytes, placement, &at);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  user_start_ = at;
  user_end_ = at + bytes;
  *start = user_start_;
  *end = user_end_;
  // The aperture covers the GGTT from 0 (4): the part of the range below its size is CPU-reachable.
  const uint64_t aperture = config_.aperture_bytes;
  *mappable_end = aperture <= user_start_ ? user_start_ : (aperture < user_end_ ? aperture : user_end_);
  return MemStatus::Ok;
}

void IntelGen4Core::release_user_range() {
  kernel::ScopedMutex lock(mutex_);
  if (user_end_ == 0) return;
  if (ggtt_ && ggtt_->ready()) (void)ggtt_->release(user_start_);
  user_start_ = user_end_ = 0;
}

MemStatus IntelGen4Core::bind_user(uint64_t address, ArrayView<const uint64_t> pages, bool snooped) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Stopped || user_end_ == 0) [[unlikely]] return MemStatus::NotReady;
  const uint64_t bytes = pages.size() * kPage;
  if (pages.size() == 0 || (address & (kPage - 1)) != 0 || address < user_start_ || address >= user_end_ ||
      bytes > user_end_ - address) [[unlikely]]
    return MemStatus::BadArgument;
  return ggtt_->bind(address, pages, gtt_cache_level(group_, snooped));
}

MemStatus IntelGen4Core::unbind_user(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Stopped || user_end_ == 0) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || ((address | bytes) & (kPage - 1)) != 0 || address < user_start_ || address >= user_end_ ||
      bytes > user_end_ - address) [[unlikely]]
    return MemStatus::BadArgument;
  if (state_ == State::Running && quirk_applies(kQuirkIdleBeforeGttRemoval, group_, config_.row->mobile, config_.vtd_active)) {
    if (wait_idle_locked(kSuspendWaitUs) != MemStatus::Ok) [[unlikely]] __atomic_add_fetch(&user_unbind_timeouts_, 1, __ATOMIC_RELAXED);
  }
  return ggtt_->unbind(address, bytes);
}

void IntelGen4Core::chipset_flush() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Running) (void)flush_.flush();
}

uint64_t IntelGen4Core::ggtt_bytes() const {
  kernel::ScopedMutex lock(mutex_);
  return state_ != State::Stopped && ggtt_ ? ggtt_->address_space() : 0;
}

// Every ring's outstanding requests passed (each waited for at most `timeout_us`). Under mutex_.
MemStatus IntelGen4Core::wait_idle_locked(uint64_t timeout_us) {
  for (Engine engine : kAllEngines) {
    if (!has(engine)) continue;
    IntelGen4Submission& sub = submission(engine);
    sub.retire();
    if (sub.outstanding() == 0) continue;
    bool failed = false;
    const MemStatus waited = sub.wait(sub.last_submitted(), timeout_us, nullptr, this, &failed);
    if (waited != MemStatus::Ok) [[unlikely]] return waited;
    sub.retire();
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- interrupts

bool IntelGen4Core::on_interrupt() {
  InterruptEvents events;
  const bool ours = interrupts_.handle(&events);
  if (events.error) __atomic_add_fetch(&error_interrupts_, 1, __ATOMIC_RELAXED);
  if (events.page_table_error) __atomic_add_fetch(&page_table_errors_, 1, __ATOMIC_RELAXED);
  if (events.pcu_event) {
    __atomic_add_fetch(&pcu_events_, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&pcu_pending_, true, __ATOMIC_RELEASE);
  }
  return ours;
}

MemStatus IntelGen4Core::service_power() {
  if (!__atomic_exchange_n(&pcu_pending_, false, __ATOMIC_ACQ_REL)) return MemStatus::Ok;
  DrpsEvent event;
  const MemStatus status = drps_.handle_event(&event);
  return status == MemStatus::NotReady ? MemStatus::Ok : status;   // (an event after disable is only acknowledged)
}

void IntelGen4Core::pump() {
  (void)on_interrupt();
  (void)service_power();
}

}  // namespace hardware::intel_gen4
