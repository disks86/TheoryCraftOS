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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRenderList.hpp"

namespace hardware::vc4_v3d {

using driver::ResourceStatus;

namespace {
constexpr uint64_t kThrottleWaitUs = 2'000'000;   // five jobs, each recovered within three hang checks, with margin
constexpr uint64_t kQuietWaitUs = kMaxJobsInFlight * 4 * kHangCheckUs + kOutOfMemoryWaitUs;
constexpr uint64_t kWaitStepUs = 1000;
}  // namespace

const char* submit_error_name(SubmitError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "bad buffer", "bad perfmon", "busy", "out of memory", "invalid", "no power"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const char* Vc4V3dDevice::start_error_name(StartError error) {
  static constexpr const char* kNames[] = {"none", "bad configuration", "out of memory", "no power", "not a V3D 2.x", "already started"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

// --- start and stop

Vc4V3dDevice::StartError Vc4V3dDevice::start(const Config& config) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) [[unlikely]] return StartError::AlreadyStarted;
  if (!config.allocator || !config.time || !config.registers || config.registers->length() < kRegisterWindowBytes || config.window.bytes == 0 ||
      (config.resources && !config.device)) [[unlikely]]
    return StartError::BadConfig;
  config_ = config;
  allocator_ = config.allocator;
  time_ = config.time;
  core_ = UniquePointer<Vc4V3dCore>::make(*allocator_, *config.registers);
  buffers_ = UniquePointer<Vc4V3dBufferManager>::make(*allocator_, *allocator_, config.window);
  jobs_ = UniquePointer<Hive<Job>>::make(*allocator_, *allocator_);
  if (!core_ || !buffers_ || !jobs_) [[unlikely]] {
    core_.reset();
    buffers_.reset();
    jobs_.reset();
    return StartError::OutOfMemory;
  }
  statistics_ = Vc4V3dStatistics{};
  hang_state_ = Vc4V3dHangState{};
  __atomic_store_n(&pending_causes_, 0u, __ATOMIC_RELAXED);
  // Step 3: the line first. The block's interrupts are still disabled, and the routine does not touch the block while it is not powered.
  line_attached_ = config.interrupts && config.has_interrupt &&
                   config.interrupts->attach(config.interrupt, config.level, config.active_high, &interrupt_routine, this, "vc4-v3d");
  // Steps 4 and 5.
  IdentifyError ident_error = IdentifyError::None;
  Optional<Identity> identity;
  const bool power = power_up();
  if (power) identity = read_identity(*config.registers, &ident_error);
  if (!power || !identity || (config.expected_version != 0 && identity->version != config.expected_version)) [[unlikely]] {
    if (power) power_down();
    if (line_attached_) config.interrupts->detach(config.interrupt, &interrupt_routine, this);
    line_attached_ = false;
    core_.reset();
    buffers_.reset();
    jobs_.reset();
    return power ? StartError::WrongIdent : StartError::NoPower;
  }
  identity_ = *identity;
  // Step 6. Step 7 is the autosuspend: the block drops its power kAutosuspendUs from now unless a job comes.
  core_->clear_binner_overflow();
  (void)work_.start("vc4-v3d", &work_routine, this);              // (no thread: poll() pumps it)
  (void)oom_work_.start("vc4-v3d-oom", &out_of_memory_routine, this);
  idle_since_us_ = time_->now_us();
  hang_armed_ = false;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&tearing_down_, false, __ATOMIC_SEQ_CST);
  __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "vc4-v3d");
  __atomic_store_n(&threaded_, housekeeping_ != nullptr && work_.threaded() && oom_work_.threaded(), __ATOMIC_RELEASE);
  return StartError::None;
}

void Vc4V3dDevice::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_ || stop_claimed_) return;   // (a second stop() while the first runs returns at once)
    stop_claimed_ = true;
    __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  }
  // Completed jobs are retired; a hung one is recovered by the hang timer meanwhile.
  (void)wait_until_quiet(kQuietWaitUs);
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  // From here no poll() runs: clients that still wait only watch the fence timeline.
  __atomic_store_n(&tearing_down_, true, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&pollers_, __ATOMIC_SEQ_CST) != 0) kernel::yield();
  {
    kernel::ScopedMutex guard(mutex_);
    // A thread still running would go on writing into memory that is about to be freed: reset the block first where it can be reset.
    if ((bin_running_ || render_running_) && powered_ && config_.has_reset && config_.resources) {
      core_->disable_interrupts();
      const ResourceStatus asserted = config_.resources->reset_assert(*config_.device, config_.reset);
      const ResourceStatus released = config_.resources->reset_release(*config_.device, config_.reset);
      if (asserted == ResourceStatus::Ok && released == ResourceStatus::Ok) {
        ++statistics_.resets;
        core_->set_up_after_power_up();
      } else {
        ++statistics_.reset_failures;
      }
    }
    fail_all_jobs();
    if (powered_) {
      core_->disable_interrupts();
      core_->clear_binner_overflow();   // (the unbind of section 7)
      power_down();
    }
  }
  work_.stop();       // (after the run in progress; a signal from the line now changes nothing)
  oom_work_.stop();
  if (line_attached_) config_.interrupts->detach(config_.interrupt, &interrupt_routine, this);
  line_attached_ = false;
  kernel::ScopedMutex guard(mutex_);
  for (Perfmon& perfmon : perfmons_) perfmon = Perfmon{};
  active_perfmon_ = 0;
  buffers_.reset();   // (frees every buffer that is left and the cache)
  pool_.release();
  overflow_slot_ = -1;
  jobs_.reset();
  core_.reset();
  stop_claimed_ = false;
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
}

// --- power (sections 7 and 15)

bool Vc4V3dDevice::power_up() {
  if (powered_) return true;
  driver::IResourceControl* resources = config_.resources;
  if (resources && config_.has_power_domain) {
    const ResourceStatus status = resources->power_on(*config_.device, config_.power_domain);
    if (status == ResourceStatus::Ok) {
      power_on_called_ = true;
    } else if (status != ResourceStatus::Unsupported) [[unlikely]] {
      ++statistics_.power_failures;
      return false;
    }
  }
  if (resources && config_.has_clock) {
    const ResourceStatus status = resources->clock_enable(*config_.device, config_.clock);
    if (status == ResourceStatus::Ok) {
      clock_on_called_ = true;
    } else if (status == ResourceStatus::Unsupported) {
      clock_assumed_ = true;   // (left as the firmware set it: if it is off, IDENT0 does not read back and start() fails)
    } else [[unlikely]] {
      if (power_on_called_) (void)resources->power_off(*config_.device, config_.power_domain);
      power_on_called_ = false;
      ++statistics_.power_failures;
      return false;
    }
  } else {
    clock_assumed_ = true;   // (no clock in the binding, or nothing to switch it with)
  }
  core_->set_up_after_power_up();
  __atomic_store_n(&powered_, true, __ATOMIC_SEQ_CST);
  core_->enable_interrupts(pool_.valid());
  ++statistics_.power_ups;
  return true;
}

void Vc4V3dDevice::power_down() {
  if (!powered_) return;
  stop_active_perfmon(true);
  core_->disable_interrupts();
  if (overflow_slot_ >= 0) {
    // The binner must not keep a slot that the pool hands to another job later (the domain may stay on in the firmware's hands).
    core_->clear_binner_overflow();
    pool_.give_back(1u << overflow_slot_);
    overflow_slot_ = -1;
  }
  oom_pending_ = false;
  __atomic_store_n(&powered_, false, __ATOMIC_SEQ_CST);
  // A fast routine that saw the block powered is done with its registers before the clock goes.
  while (__atomic_load_n(&in_routine_, __ATOMIC_SEQ_CST) != 0) kernel::yield();
  driver::IResourceControl* resources = config_.resources;
  if (clock_on_called_) (void)resources->clock_disable(*config_.device, config_.clock);
  if (power_on_called_) (void)resources->power_off(*config_.device, config_.power_domain);
  clock_on_called_ = power_on_called_ = false;
  ++statistics_.power_downs;
}

bool Vc4V3dDevice::ensure_pool() {
  if (pool_.valid()) return true;
  if (pool_.allocate(*allocator_, config_.window) != Vc4V3dBinnerPool::Error::None) [[unlikely]] return false;
  // "First use" (7): OUTOMEM is enabled only now, and later power-ups enable it with the others.
  if (powered_) core_->enable_out_of_memory();
  return true;
}

// --- interrupts (section 14)

bool Vc4V3dDevice::interrupt_routine(void* context) {
  Vc4V3dDevice* device = static_cast<Vc4V3dDevice*>(context);
  __atomic_add_fetch(&device->in_routine_, 1u, __ATOMIC_SEQ_CST);
  uint32_t causes = 0;
  if (__atomic_load_n(&device->powered_, __ATOMIC_SEQ_CST)) causes = device->core_->acknowledge();
  __atomic_sub_fetch(&device->in_routine_, 1u, __ATOMIC_SEQ_CST);
  if (causes == 0) {
    __atomic_add_fetch(&device->spurious_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  __atomic_fetch_or(&device->pending_causes_, causes, __ATOMIC_ACQ_REL);
  device->work_.signal();
  return true;
}

void Vc4V3dDevice::work_routine(void* context) {
  Vc4V3dDevice* device = static_cast<Vc4V3dDevice*>(context);
  kernel::ScopedMutex guard(device->mutex_);
  device->service();
}

void Vc4V3dDevice::process_interrupts() {
  if (!line_attached_ && powered()) (void)interrupt_routine(this);
  kernel::ScopedMutex guard(mutex_);
  service();
}

void Vc4V3dDevice::service() {
  if (!core_) return;
  const uint32_t causes = __atomic_exchange_n(&pending_causes_, 0u, __ATOMIC_ACQ_REL);
  if (causes == 0) return;
  ++statistics_.interrupts;
  if ((causes & reg::kIntOutomem) && !oom_pending_) {
    oom_pending_ = true;
    oom_work_.signal();
  }
  // FLDONE first: a job that finished binning joins the render queue behind the one FRDONE may retire below (14, handler steps 3 and 4).
  if ((causes & reg::kIntFldone) && bin_running_) {
    Job* job = bin_queue_.pop();
    bin_running_ = false;
    ++statistics_.bin_jobs;
    if (job) (void)render_queue_.push(job);   // (cannot be full: at most kMaxJobsInFlight jobs exist)
    start_render();
  }
  if ((causes & reg::kIntFrdone) && render_running_) {
    Job* job = render_queue_.pop();
    render_running_ = false;
    ++statistics_.render_jobs;
    if (job) retire(job, false);
    start_render();
    // The perfmon stops counting once nothing that uses it is left (17).
    if (active_perfmon_ != 0 && pipeline_idle()) {
      const Job* next = bin_queue_.front();
      if (!next || next->perfmon != active_perfmon_) stop_active_perfmon(true);
    }
  }
  start_bin();
  if (!bin_running_ && !render_running_) hang_armed_ = false;
}

// --- queues (section 10)

bool Vc4V3dDevice::pipeline_idle() const { return !bin_running_ && !render_running_ && render_queue_.count == 0; }

void Vc4V3dDevice::start_render() {
  if (render_running_ || render_queue_.count == 0 || !powered_) return;
  const Job* job = render_queue_.front();
  core_->start_thread(ControlThread::Render, job->rcl_start, job->rcl_end);
  render_running_ = true;
  arm_hang_timer();
}

void Vc4V3dDevice::start_bin() {
  while (!bin_running_ && bin_queue_.count != 0) {
    Job* job = bin_queue_.front();
    if (job->perfmon != active_perfmon_) {
      // A job runs only while its perfmon (or none) is the active one: it waits until the jobs ahead of it are done (17).
      if (!pipeline_idle()) return;
      switch_perfmon(job->perfmon);
    }
    if (!powered_ && !power_up()) [[unlikely]] {
      fail_all_jobs();
      return;
    }
    if (job->bcl_start == job->bcl_end) {
      // No binning list: straight to rendering (10.2), still in order behind the jobs before it.
      (void)bin_queue_.pop();
      (void)render_queue_.push(job);
      start_render();
      continue;
    }
    core_->start_thread(ControlThread::Bin, job->bcl_start, job->bcl_end);
    bin_running_ = true;
    arm_hang_timer();
    return;
  }
}

void Vc4V3dDevice::free_job(Job* job) {
  pool_.give_back(job->slots);
  for (Vc4V3dBuffer* buffer : job->buffers) buffers_->release(buffer);
  (void)jobs_->erase(job);   // (the job memory and the rendering list go with it)
  if (in_flight_ > 0) --in_flight_;
  if (in_flight_ == 0) idle_since_us_ = time_->now_us();
}

void Vc4V3dDevice::retire(Job* job, bool failed) {
  const uint64_t seqno = job->seqno;
  free_job(job);
  ++(failed ? statistics_.jobs_failed : statistics_.jobs_done);
  timeline_.signal(seqno, failed);
}

void Vc4V3dDevice::fail_all_jobs() {
  // Render queue first: its jobs are older than every job still in the bin queue, and fences are signalled in order.
  if (render_running_ || bin_running_) stop_active_perfmon(false);
  render_running_ = bin_running_ = false;
  while (Job* job = render_queue_.pop()) retire(job, true);
  while (Job* job = bin_queue_.pop()) retire(job, true);
  hang_armed_ = false;
}

// --- the out-of-memory worker (section 14)

void Vc4V3dDevice::out_of_memory_routine(void* context) { static_cast<Vc4V3dDevice*>(context)->out_of_memory_worker(); }

bool Vc4V3dDevice::supply_overflow() {
  kernel::ScopedMutex guard(mutex_);
  if (!core_ || !powered_ || !pool_.valid() || !oom_pending_) return true;   // (powered down or recovered meanwhile: nothing to supply)
  if (!core_->out_of_memory_asserted()) {
    // The OUTOMEM was read by a second run of the fast routine before the last supply cleared it: the binner has memory. That run masked OUTOMEM
    // again, so only the re-enable of step 4 is due; another slot would overwrite BPOA/BPOS under a binner that is not waiting for them.
    core_->enable_out_of_memory();
    ++statistics_.stale_out_of_memory;
    oom_pending_ = false;
    return true;
  }
  const Optional<uint32_t> slot = pool_.take();
  if (!slot) return false;
  // Step 2: the slot the binner had is now the binning job's (freed when it renders); without one, the last job queued for render's; else free.
  if (overflow_slot_ >= 0) {
    Job* owner = bin_running_ ? bin_queue_.front() : render_queue_.back();
    if (owner) owner->slots |= 1u << overflow_slot_;
    else pool_.give_back(1u << overflow_slot_);
  }
  overflow_slot_ = static_cast<int32_t>(*slot);
  core_->supply_overflow(pool_.slot_bus(*slot), Vc4V3dBinnerPool::kSlotBytes);   // steps 3 and 4
  ++statistics_.out_of_memory;
  oom_pending_ = false;
  return true;
}

void Vc4V3dDevice::out_of_memory_worker() {
  for (uint64_t waited = 0;; waited += kWaitStepUs) {
    if (supply_overflow()) return;
    if (waited >= kOutOfMemoryWaitUs) [[unlikely]] {
      // Linux logs an error here. OUTOMEM stays masked; the binner waits, and the hang timer recovers the job if nothing frees a slot.
      kernel::ScopedMutex guard(mutex_);
      ++statistics_.out_of_memory_timeouts;
      oom_pending_ = false;
      return;
    }
    process_interrupts();   // (renders that complete free slots)
    time_->delay_us(kWaitStepUs);
  }
}

// --- hang detection and recovery (section 15)

void Vc4V3dDevice::arm_hang_timer() {
  if (hang_armed_) return;
  hang_armed_ = true;
  hang_cleared_ = false;
  hang_checked_us_ = time_->now_us();
  hang_ct0ca_ = core_->current_address(ControlThread::Bin);
  hang_ct1ca_ = core_->current_address(ControlThread::Render);
}

void Vc4V3dDevice::check_hang() {
  if (!bin_running_ && !render_running_) {
    hang_armed_ = false;   // step 2: nothing queued on the threads, stop watching
    return;
  }
  if (!hang_armed_) {
    arm_hang_timer();
    return;
  }
  const uint64_t now = time_->now_us();
  if (now - hang_checked_us_ < kHangCheckUs) return;
  const uint32_t ct0 = core_->current_address(ControlThread::Bin);
  const uint32_t ct1 = core_->current_address(ControlThread::Render);
  if ((bin_running_ && ct0 != hang_ct0ca_) || (render_running_ && ct1 != hang_ct1ca_)) {
    hang_ct0ca_ = ct0;
    hang_ct1ca_ = ct1;
    hang_cleared_ = false;
    hang_checked_us_ = now;
    return;
  }
  if (!hang_cleared_) {
    // Step 3, GFXH-16: the instruction and uniform caches may have livelocked.
    core_->clear_shader_caches();
    hang_cleared_ = true;
    ++statistics_.stall_cache_clears;
    hang_checked_us_ = now;
    return;
  }
  recover();
}

void Vc4V3dDevice::recover() {
  ++statistics_.hangs;
  // Step 4: the state, for debugging.
  hang_state_ = Vc4V3dHangState{};
  hang_state_.valid = true;
  if (bin_running_ && bin_queue_.front()) {
    hang_state_.bin_seqno = bin_queue_.front()->seqno;
    hang_state_.start_bin = bin_queue_.front()->bcl_start;
  }
  if (render_running_ && render_queue_.front()) {
    hang_state_.render_seqno = render_queue_.front()->seqno;
    hang_state_.start_render = render_queue_.front()->rcl_start;
  }
  core_->capture_hang_state(&hang_state_.registers);
  // 4.1 to 4.3.
  core_->disable_interrupts();
  bool reset = false;
  if (config_.has_reset && config_.resources) {
    const ResourceStatus asserted = config_.resources->reset_assert(*config_.device, config_.reset);
    const ResourceStatus released = config_.resources->reset_release(*config_.device, config_.reset);
    reset = asserted == ResourceStatus::Ok && released == ResourceStatus::Ok;
    ++(reset ? statistics_.resets : statistics_.reset_failures);
    if (reset) core_->set_up_after_power_up();
  }
  if (reset && overflow_slot_ >= 0) {
    // The reset took the overflow memory from the binner: the slot goes with the job that was binning, or back to the pool.
    Job* owner = bin_running_ ? bin_queue_.front() : nullptr;
    if (owner) owner->slots |= 1u << overflow_slot_;
    else pool_.give_back(1u << overflow_slot_);
    overflow_slot_ = -1;
  }
  (void)__atomic_exchange_n(&pending_causes_, 0u, __ATOMIC_ACQ_REL);   // (causes from before the reset are void)
  oom_pending_ = false;
  core_->enable_interrupts(pool_.valid());
  // 4.4: the bin job is stopped (its perfmon without capturing) and binned again. 4.5: the render job is retired.
  if (bin_running_ || render_running_) stop_active_perfmon(false);
  bin_running_ = false;
  if (render_running_) {
    render_running_ = false;
    if (Job* job = render_queue_.pop()) retire(job, true);
  }
  hang_armed_ = false;
  start_bin();
  start_render();
  // 4.6.
  if (bin_running_ || render_running_) arm_hang_timer();
}

// --- performance monitors (section 17)

Vc4V3dDevice::Perfmon* Vc4V3dDevice::find_perfmon(uint32_t id) {
  if (id == 0) return nullptr;
  for (Perfmon& perfmon : perfmons_)
    if (perfmon.id == id) return &perfmon;
  return nullptr;
}

bool Vc4V3dDevice::perfmon_in_use(uint32_t id) const {
  const auto uses = [id](const JobQueue& queue) {
    for (uint32_t i = 0; i < queue.count; ++i)
      if (queue.items[(queue.head + i) % JobQueue::kCapacity]->perfmon == id) return true;
    return false;
  };
  return uses(bin_queue_) || uses(render_queue_);
}

void Vc4V3dDevice::stop_active_perfmon(bool capture) {
  if (active_perfmon_ == 0) return;
  Perfmon* perfmon = find_perfmon(active_perfmon_);
  uint64_t discarded[kMaxPerfCounters] = {};
  ArrayView<uint64_t> totals = capture && perfmon ? ArrayView<uint64_t>(perfmon->totals).first(active_count_)
                                                  : ArrayView<uint64_t>(discarded).first(active_count_);
  if (powered_) (void)core_->stop_counters(totals);
  active_perfmon_ = 0;
  active_count_ = 0;
}

void Vc4V3dDevice::switch_perfmon(uint32_t id) {
  stop_active_perfmon(true);
  Perfmon* perfmon = find_perfmon(id);
  if (!perfmon || !powered_) return;
  if (core_->start_counters(ArrayView<const uint8_t>(perfmon->events).first(perfmon->count))) {
    active_perfmon_ = id;
    active_count_ = perfmon->count;
  }
}

uint32_t Vc4V3dDevice::create_perfmon(ArrayView<const uint8_t> events) {
  if (events.empty() || events.size() > kMaxPerfCounters) [[unlikely]] return 0;
  for (uint8_t event : events)
    if (event >= Vc4V3dCore::kPerfEvents) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return 0;
  for (Perfmon& perfmon : perfmons_) {
    if (perfmon.id != 0) continue;
    perfmon = Perfmon{};
    perfmon.id = next_perfmon_id_++;
    if (next_perfmon_id_ == 0) next_perfmon_id_ = 1;
    perfmon.count = static_cast<uint32_t>(events.size());
    for (uint32_t i = 0; i < perfmon.count; ++i) perfmon.events[i] = events[i];
    return perfmon.id;
  }
  return 0;
}

bool Vc4V3dDevice::destroy_perfmon(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Perfmon* perfmon = find_perfmon(id);
  if (!perfmon || perfmon_in_use(id)) [[unlikely]] return false;
  if (active_perfmon_ == id) stop_active_perfmon(false);
  *perfmon = Perfmon{};
  return true;
}

bool Vc4V3dDevice::perfmon_values(uint32_t id, ArrayView<uint64_t> out) {
  kernel::ScopedMutex guard(mutex_);
  Perfmon* perfmon = find_perfmon(id);
  if (!perfmon || out.size() < perfmon->count) [[unlikely]] return false;
  if (active_perfmon_ == id) {
    if (!pipeline_idle() || perfmon_in_use(id)) return false;   // (still counting: ask again once its jobs are done)
    stop_active_perfmon(true);
  }
  for (uint32_t i = 0; i < perfmon->count; ++i) out[i] = perfmon->totals[i];
  return true;
}

// --- buffers

BufferError Vc4V3dDevice::create_buffer(uint32_t bytes, BufferKind kind, Vc4V3dBuffer** out) {
  *out = nullptr;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_ || !accepting_) [[unlikely]] return BufferError::NotFound;
    if (!ensure_pool()) [[unlikely]] return BufferError::OutOfMemory;
  }
  return buffers_->create(bytes, kind, out);
}

BufferError Vc4V3dDevice::create_shader_buffer(ConstByteView code, Vc4V3dBuffer** out) {
  *out = nullptr;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_ || !accepting_) [[unlikely]] return BufferError::NotFound;
    if (!ensure_pool()) [[unlikely]] return BufferError::OutOfMemory;
  }
  return buffers_->create_shader(code, out);
}

// --- submission

void Vc4V3dDevice::wait_slice() {
  if (!threaded()) poll();
  else kernel::sleep_us(100);
  time_->delay_us(kWaitStepUs);
}

SubmitError Vc4V3dDevice::submit(const Vc4V3dSubmit& submit, ArrayView<Vc4V3dBuffer* const> buffers, uint32_t perfmon, uint64_t* seqno) {
  *seqno = 0;
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return SubmitError::Stopped;
  // 10.7: at most kMaxJobsInFlight jobs at once; the submitter waits for the oldest.
  Job* job = nullptr;
  for (uint64_t waited = 0;; waited += kWaitStepUs) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (!started_ || !accepting_) [[unlikely]] return SubmitError::Stopped;
      if (perfmon != 0 && !find_perfmon(perfmon)) [[unlikely]] return SubmitError::BadPerfmon;
      if (in_flight_ < kMaxJobsInFlight) {
        job = jobs_->emplace(*allocator_);
        if (!job) [[unlikely]] return SubmitError::OutOfMemory;
        ++in_flight_;
        break;
      }
    }
    if (waited >= kThrottleWaitUs) [[unlikely]] return SubmitError::Busy;
    wait_slice();
  }
  job->perfmon = perfmon;
  const auto abandon = [&](SubmitError error) {
    kernel::ScopedMutex guard(mutex_);
    free_job(job);
    return error;
  };

  // The buffer list: every buffer held until the job retires.
  List<Vc4V3dJobBuffer> resolved(*allocator_);
  if (!resolved.reserve(buffers.size()) || !job->buffers.reserve(buffers.size())) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  for (Vc4V3dBuffer* buffer : buffers) {
    if (!buffers_->acquire(buffer)) [[unlikely]] return abandon(SubmitError::BadBuffer);
    (void)job->buffers.push_back(buffer);   // (reserved)
    Vc4V3dJobBuffer entry;
    entry.bus = buffer->bus();
    entry.bytes = buffer->size();
    entry.shader = buffer->shader();
    entry.shader_offset = buffer->shader_offset();
    (void)resolved.push_back(entry);
  }

  // A binning list needs the pool ("First use", 7) and a slot of it (9); with all 32 taken, renders that complete give some back.
  const bool binning = !submit.bin_cl.empty();
  uint32_t slot = 0;
  if (binning) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (!ensure_pool()) [[unlikely]] {
        free_job(job);
        return SubmitError::OutOfMemory;
      }
    }
    for (uint64_t waited = 0;; waited += kWaitStepUs) {
      const Optional<uint32_t> taken = pool_.take();
      if (taken) {
        slot = *taken;
        kernel::ScopedMutex guard(mutex_);
        job->slots = 1u << slot;
        break;
      }
      if (waited >= kOutOfMemoryWaitUs) [[unlikely]] return abandon(SubmitError::Busy);
      wait_slice();
    }
  }

  // 10.6 and 10.7: the job memory, validated.
  Vc4V3dSubmit checked = submit;
  checked.buffers = resolved.view();
  const uint64_t bound = job_memory_bound(checked);
  if (bound == 0) [[unlikely]] {
    note_job_error(JobError::BadArguments);
    return abandon(SubmitError::Invalid);
  }
  if (!job->memory.allocate(*allocator_, bound, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  const Optional<uint32_t> memory_bus = bus_address(config_.window, job->memory.bus(), job->memory.size());
  if (!memory_bus) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  Vc4V3dBinSlot bin_slot;
  if (binning) {
    bin_slot.bus = pool_.slot_bus(slot);
    bin_slot.memory = pool_.slot_view(slot);
  }
  Vc4V3dValidatedJob validated;
  const JobError error = validate_job(*allocator_, checked, job->memory.view(), *memory_bus, binning ? &bin_slot : nullptr, &validated);
  note_job_error(error);
  if (error == JobError::OutOfMemory) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  if (error != JobError::None) [[unlikely]] return abandon(SubmitError::Invalid);

  // 10.4: the rendering list, in its own buffer.
  Vc4V3dControlList list(*allocator_);
  const RenderListError rendered = build_render_list(validated.frame, list);
  if (rendered == RenderListError::OutOfMemory) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  if (rendered != RenderListError::None) [[unlikely]] {
    note_job_error(JobError::BadSurface);
    return abandon(SubmitError::Invalid);
  }
  if (!job->rcl.allocate(*allocator_, list.size(), kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  const Optional<uint32_t> rcl_bus = bus_address(config_.window, job->rcl.bus(), job->rcl.size());
  if (!rcl_bus) [[unlikely]] return abandon(SubmitError::OutOfMemory);
  (void)job->rcl.view().copy_from(list.bytes());   // (sized for it)
  job->rcl_start = *rcl_bus;
  job->rcl_end = *rcl_bus + static_cast<uint32_t>(list.size());
  if (validated.bcl_bytes != 0) {
    job->bcl_start = validated.bcl_start;
    job->bcl_end = validated.bcl_end;
  }
  // 10.2 step 1: everything the CPU wrote reaches memory before a doorbell.
  job->memory.clean();
  job->rcl.clean();
  if (binning) pool_.clean_slot(slot);

  kernel::ScopedMutex guard(mutex_);
  if (!accepting_ || (perfmon != 0 && !find_perfmon(perfmon))) [[unlikely]] {
    free_job(job);
    return accepting_ ? SubmitError::BadPerfmon : SubmitError::Stopped;
  }
  if (!powered_ && !power_up()) [[unlikely]] {
    free_job(job);
    return SubmitError::NoPower;
  }
  job->seqno = timeline_.create();   // (under mutex_: seqnos are handed out in queue order)
  (void)bin_queue_.push(job);         // (cannot be full: at most kMaxJobsInFlight jobs exist)
  ++statistics_.jobs_submitted;
  *seqno = job->seqno;
  start_bin();
  return SubmitError::None;
}

driver::FenceStatus Vc4V3dDevice::wait(uint64_t seqno, uint64_t timeout_us) {
  if (seqno == 0 || seqno > timeline_.last_created()) [[unlikely]] return driver::FenceStatus::Failed;
  for (uint64_t waited = 0;;) {
    if (!threaded()) poll();
    if (timeline_.finished(seqno)) return timeline_.wait(seqno, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    const uint64_t left = timeout_us - waited;
    if (threaded()) {
      const uint64_t slice = left < kHousekeepingUs ? left : kHousekeepingUs;
      (void)timeline_.wait(seqno, slice);
      waited += slice;
    } else {
      const uint64_t slice = left < 100 ? left : 100;
      time_->delay_us(slice);
      waited += slice;
    }
  }
}

void Vc4V3dDevice::poll() {
  if (!started()) return;
  __atomic_add_fetch(&pollers_, 1u, __ATOMIC_SEQ_CST);
  if (!__atomic_load_n(&tearing_down_, __ATOMIC_SEQ_CST)) {
    process_interrupts();
    (void)work_.pump();
    (void)oom_work_.pump();   // (runs the out-of-memory worker here when it has no thread; it waits without the lock)
    housekeep();
  }
  __atomic_sub_fetch(&pollers_, 1u, __ATOMIC_SEQ_CST);
}

void Vc4V3dDevice::housekeep() {
  kernel::ScopedMutex guard(mutex_);
  if (!core_) return;
  check_hang();
  // Runtime power management (15): kAutosuspendUs after the last job, the block goes down until the next one.
  if (powered_ && in_flight_ == 0 && bin_queue_.count == 0 && render_queue_.count == 0 && time_->now_us() - idle_since_us_ >= kAutosuspendUs)
    power_down();
}

void Vc4V3dDevice::housekeeping_main(void* context) {
  Vc4V3dDevice* device = static_cast<Vc4V3dDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

bool Vc4V3dDevice::wait_until_quiet(uint64_t limit_us) {
  for (uint64_t waited = 0;; waited += kWaitStepUs) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (in_flight_ == 0) return true;
    }
    if (waited >= limit_us) return false;
    wait_slice();
  }
}

bool Vc4V3dDevice::suspend() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) return true;
    __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  }
  if (!wait_until_quiet(kQuietWaitUs)) [[unlikely]] {
    kernel::ScopedMutex guard(mutex_);
    if (!stopping_) __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
    return false;
  }
  kernel::ScopedMutex guard(mutex_);
  power_down();
  return true;
}

void Vc4V3dDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (started_ && !stopping_) {
    idle_since_us_ = time_->now_us();
    __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);   // (the power comes back with the first job)
  }
}

Vc4V3dStatistics Vc4V3dDevice::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  Vc4V3dStatistics s = statistics_;
  s.spurious_interrupts = __atomic_load_n(&spurious_, __ATOMIC_RELAXED);
  return s;
}

Vc4V3dHangState Vc4V3dDevice::hang_state() const {
  kernel::ScopedMutex guard(mutex_);
  return hang_state_;
}

}  // namespace hardware::vc4_v3d
