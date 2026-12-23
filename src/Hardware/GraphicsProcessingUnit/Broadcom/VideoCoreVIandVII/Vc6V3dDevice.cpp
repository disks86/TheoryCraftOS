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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTiles.hpp"

namespace hardware::vc6_v3d {

namespace {
constexpr uint32_t out_of_memory_bit(uint32_t version) { return core_bit(reg::kCoreIntOutomem, version); }
constexpr uint32_t kTfuUseCoefficients = 1u << 31;   // COEF0.USECOEF on 4.x (section 5.2)
constexpr uint32_t kHubMmuBits = reg::kHubIntMmuWrv | reg::kHubIntMmuPti | reg::kHubIntMmuCap;
constexpr uint64_t kDrainLimitUs = (kQueueDepth + 1) * (kJobTimeoutUs + 100'000) * 2;

template <typename T>
T exchange_zero(T* value) {
  return __atomic_exchange_n(value, T{0}, __ATOMIC_ACQ_REL);
}

// Little-endian words in buffer memory (the GPU's byte order), bounds-checked: false when [offset, offset + bytes) is outside the view.
bool read_le(ByteView view, uint64_t offset, uint32_t bytes, uint64_t* out) {
  ByteView part;
  if (!view.try_subview(offset, bytes, &part)) [[unlikely]] return false;
  uint64_t v = 0;
  for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{part[i]} << (8 * i);
  *out = v;
  return true;
}
bool write_le(ByteView view, uint64_t offset, uint32_t bytes, uint64_t value) {
  ByteView part;
  if (!view.try_subview(offset, bytes, &part)) [[unlikely]] return false;
  for (uint32_t i = 0; i < bytes; ++i) part[i] = uint8_t(value >> (8 * i));
  return true;
}
// Whether [offset, offset + bytes) lies inside a buffer of `size` bytes, without wrapping.
constexpr bool inside(uint64_t size, uint64_t offset, uint64_t bytes) { return offset <= size && bytes <= size - offset; }

constexpr uint32_t kTimestampBytes = 8;
constexpr uint32_t kMaxWorkgroupCount = 0xFFFF;   // CFG0-2 hold the count in bits 31:16
constexpr uint32_t kMaxWorkgroupSize = 256;        // 11.7
}  // namespace

const char* queue_name(Queue queue) {
  static constexpr const char* kNames[] = {"bin", "render", "tfu", "csd", "cache_clean", "cpu"};
  const uint32_t index = static_cast<uint32_t>(queue);
  return index < kQueueCount ? kNames[index] : "?";
}

const char* submit_error_name(SubmitError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "device lost", "bad job", "not mapped", "bad fence", "queue full",
                                           "no such performance monitor", "a global performance monitor is set", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const char* job_error_name(JobError error) {
  static constexpr const char* kNames[] = {"none", "hang", "dependency failed", "stopped", "power failed", "cache clean timed out", "device lost",
                                                "bad CPU job"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const char* buffer_error_name(BufferError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "bad size", "out of memory", "out of GPU addresses", "beyond the MMU's physical limit",
                                           "MMU flush failed"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const char* Vc6V3dDevice::start_error_name(StartError error) {
  static constexpr const char* kNames[] = {"none", "bad configuration", "out of memory", "power-up failed", "SMS power-on failed", "identification",
                                           "MMU bring-up failed"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

// --- start and stop

Vc6V3dDevice::StartError Vc6V3dDevice::start(const Config& config) {
  {
    kernel::ScopedMutex guard(mutex_);
    if (started_) [[unlikely]] return StartError::BadConfig;
    const Vc6V3dChipInfo* chip = config.chip;
    if (!config.allocator || !config.time || !chip || !config.hub || !config.core) [[unlikely]] return StartError::BadConfig;
    if ((chip->needs_sms && !config.sms) || (chip->needs_gca && !config.gca)) [[unlikely]] return StartError::BadConfig;
    if (config.cpu_page_bytes < kPageBytes || (config.cpu_page_bytes & (config.cpu_page_bytes - 1)) != 0) [[unlikely]] return StartError::BadConfig;
    if ((config.has_power_domain || config.has_clock || config.has_reset) && config.resources && !config.device) [[unlikely]] return StartError::BadConfig;
    config_ = config;
    allocator_ = config.allocator;
    time_ = config.time;
    failed_step_ = "";
    identity_error_ = IdentityError::None;
    resource_status_ = driver::ResourceStatus::Ok;
    clock_assumed_ = false;
    lost_ = false;
    statistics_ = Vc6V3dStatistics{};
    space_ = UniquePointer<Vc6V3dAddressSpace>::make(*allocator_, *allocator_);
    mmu_ = UniquePointer<Vc6V3dMmu>::make(*allocator_, *config.hub, *time_, chip->version);
    caches_ = UniquePointer<Vc6V3dCaches>::make(*allocator_, *config.core, config.gca, *time_, chip->version);
    if (!space_ || !mmu_ || !caches_ || !space_->initialize()) [[unlikely]] {
      failed_step_ = "page table";
      space_ = UniquePointer<Vc6V3dAddressSpace>();
      mmu_ = UniquePointer<Vc6V3dMmu>();
      caches_ = UniquePointer<Vc6V3dCaches>();
      return StartError::OutOfMemory;
    }
    space_->set_large_pages(config.large_pages);
    core_sources_ = core_interrupt_sources(chip->version);
    hub_sources_ = hub_interrupt_sources(chip->version);

    // 7.1 step 6 with the identification of steps 7-9 before any interrupt is enabled (the note after step 10).
    StartError error = StartError::None;
    if (!resources_on()) [[unlikely]] {
      error = StartError::PowerFailed;
    } else if (config_.sms && sms_power_on(*config_.sms, *time_) != SmsStatus::Ok) [[unlikely]] {
      failed_step_ = "SMS power-on";
      resources_off();
      error = StartError::SmsFailed;
    } else {
      identity_ = read_identity(*config_.hub, *config_.core);
      identity_error_ = check_identity(identity_, *chip);
      if (identity_error_ != IdentityError::None) [[unlikely]] {
        failed_step_ = identity_error_name(identity_error_);
        if (config_.sms) (void)sms_power_off(*config_.sms, *time_);
        resources_off();
        error = StartError::Identity;
      } else {
        features_ = features_of(identity_);
        widths_ = mmu_->read_widths();
        space_->set_physical_bits(widths_.pa_bits);
        if (!restore_state()) [[unlikely]] {
          irq_off();
          if (config_.sms) (void)sms_power_off(*config_.sms, *time_);
          resources_off();
          error = StartError::MmuFailed;
        }
      }
    }
    if (error != StartError::None) [[unlikely]] {
      ++statistics_.power_up_failures;
      space_ = UniquePointer<Vc6V3dAddressSpace>();
      mmu_ = UniquePointer<Vc6V3dMmu>();
      caches_ = UniquePointer<Vc6V3dCaches>();
      return error;
    }
    powered_ = true;
    ++statistics_.power_ups;
    for (QueueState& s : queues_) {
      s.head = s.count = 0;
      s.running = false;
      s.failed_next = 0;
      s.statistics = Vc6V3dQueueStatistics{};
    }
    perfmon_barrier_ = Vc6V3dFence{};
    // Section 14.1: without a core line the hub line carries both blocks.
    hub_attached_ = core_attached_ = false;
    if (config_.interrupts) {
      if (config_.has_core_line) {
        if (config_.has_hub_line) hub_attached_ = config_.interrupts->attach(config_.hub_line, true, true, &hub_routine, this, "v3d-hub");
        core_attached_ = config_.interrupts->attach(config_.core_line, true, true, &core_routine, this, "v3d-core");
      } else if (config_.has_hub_line) {
        hub_attached_ = config_.interrupts->attach(config_.hub_line, true, true, &shared_routine, this, "v3d");
      }
    }
    (void)work_.start("v3d", &work_routine, this);   // (no thread: poll() pumps it)
    idle_since_us_ = time_->now_us();
    __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
    __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
    __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  }
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "v3d");
  return StartError::None;
}

void Vc6V3dDevice::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) return;
    __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
    __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  }
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    // The running jobs die with the power: quiet the device first, then fail everything that was queued.
    for (QueueState& s : queues_) s.running = false;
    if (powered_ && !power_down()) [[unlikely]] {
      resources_off();   // (the SMS refused to power off: the domain goes all the same)
      powered_ = false;
    }
    fail_all(JobError::Stopped);
    active_perfmon_ = 0;
    release_overflow(true);
  }
  if (hub_attached_) config_.interrupts->detach(config_.hub_line, config_.has_core_line ? &hub_routine : &shared_routine, this);
  if (core_attached_) config_.interrupts->detach(config_.core_line, &core_routine, this);
  hub_attached_ = core_attached_ = false;
  work_.stop();
  kernel::ScopedMutex guard(mutex_);
  space_ = UniquePointer<Vc6V3dAddressSpace>();
  mmu_ = UniquePointer<Vc6V3dMmu>();
  caches_ = UniquePointer<Vc6V3dCaches>();
  for (Perfmon& m : perfmons_) m = Perfmon{};
  global_perfmon_ = 0;
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
}

bool Vc6V3dDevice::powered() const {
  kernel::ScopedMutex guard(mutex_);
  return powered_;
}

// --- power

bool Vc6V3dDevice::resources_on() {
  if (resources_on_) return true;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    if (config_.has_power_domain) {
      resource_status_ = r->power_on(*config_.device, "");
      if (resource_status_ != driver::ResourceStatus::Ok) [[unlikely]] {
        failed_step_ = "power domain";
        return false;
      }
    }
    if (config_.has_clock) {
      const driver::ResourceStatus s = r->clock_enable(*config_.device, "");
      if (s == driver::ResourceStatus::Unsupported) {
        clock_assumed_ = true;   // the firmware's clock (section 8): left as it set it
      } else if (s != driver::ResourceStatus::Ok) [[unlikely]] {
        resource_status_ = s;
        failed_step_ = "clock";
        if (config_.has_power_domain) (void)r->power_off(*config_.device, "");
        return false;
      }
    }
  }
  resources_on_ = true;
  return true;
}

void Vc6V3dDevice::resources_off() {
  if (!resources_on_) return;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    if (config_.has_clock && !clock_assumed_) (void)r->clock_disable(*config_.device, "");
    if (config_.has_power_domain) (void)r->power_off(*config_.device, "");
  }
  resources_on_ = false;
}

void Vc6V3dDevice::irq_on() {
  __atomic_store_n(&irq_enabled_, true, __ATOMIC_SEQ_CST);
  enable_interrupts(*config_.hub, *config_.core, version());
}

void Vc6V3dDevice::irq_off() {
  __atomic_store_n(&irq_enabled_, false, __ATOMIC_SEQ_CST);
  // A routine that saw the flag set may still be reading the status: let it finish before the registers go away.
  while (__atomic_load_n(&in_routine_, __ATOMIC_SEQ_CST) != 0) {
  }
  mask_interrupts(*config_.hub, *config_.core);
}

bool Vc6V3dDevice::restore_state() {
  write_invariant_state(*config_.core, version());
  if (mmu_->enable(space_->table_bus(), space_->scratch_bus()) != MmuStatus::Ok) [[unlikely]] {
    failed_step_ = "MMU";
    ++statistics_.mmu_flush_failures;
    return false;
  }
  irq_on();
  if (global_perfmon_) switch_perfmon(0);   // (the global monitor is the target whatever the job)
  return true;
}

bool Vc6V3dDevice::power_up() {
  if (powered_) return true;
  if (lost_) [[unlikely]] return false;
  // 15.3 resume: the domain and the clock, the SMS power-on and reset, invariant state, MMU, interrupts, the global monitor.
  if (!resources_on()) [[unlikely]] {
    ++statistics_.power_up_failures;
    return false;
  }
  if (config_.sms && sms_power_on(*config_.sms, *time_) != SmsStatus::Ok) [[unlikely]] {
    failed_step_ = "SMS power-on";
    resources_off();
    ++statistics_.power_up_failures;
    return false;
  }
  if (!restore_state()) [[unlikely]] {
    irq_off();
    if (config_.sms) (void)sms_power_off(*config_.sms, *time_);
    resources_off();
    ++statistics_.power_up_failures;
    return false;
  }
  powered_ = true;
  ++statistics_.power_ups;
  idle_since_us_ = time_->now_us();
  return true;
}

bool Vc6V3dDevice::power_down() {
  if (!powered_) return true;
  // 15.3 suspend, steps 1-7.
  perfmon_stop(true);
  irq_off();
  if (caches_->clean() != CacheStatus::Ok) [[unlikely]] ++statistics_.cache_clean_timeouts;
  if (!gmp_stop(*config_.hub, *config_.core, *time_, version())) [[unlikely]] ++statistics_.axi_idle_timeouts;
  if (config_.gca && version() < 41 && !gca_safe_shutdown(*config_.gca, *time_)) [[unlikely]] ++statistics_.gca_timeouts;
  if (config_.sms && sms_power_off(*config_.sms, *time_) != SmsStatus::Ok) [[unlikely]] {
    // Step 6: stay on (STOP_REQ cleared in the right window, interrupts back, the global monitor running again).
    gmp_release(*config_.hub, *config_.core, version());
    irq_on();
    if (global_perfmon_) switch_perfmon(0);
    ++statistics_.suspend_refusals;
    return false;
  }
  resources_off();
  powered_ = false;
  ++statistics_.power_downs;
  return true;
}

bool Vc6V3dDevice::gpu_reset() {
  // 15.4.
  statistics_.last_error_status = config_.core->read32(reg::kCoreErrStat);
  irq_off();
  if (config_.gca && version() < 41 && !gca_safe_shutdown(*config_.gca, *time_)) [[unlikely]] ++statistics_.gca_timeouts;
  bool reset = true;
  if (config_.sms && sms_reset(*config_.sms, *time_) != SmsStatus::Ok) [[unlikely]] {
    failed_step_ = "SMS reset";
    reset = false;
  }
  if (reset && config_.has_reset && config_.resources) {
    resource_status_ = config_.resources->reset_assert(*config_.device, "");
    if (resource_status_ == driver::ResourceStatus::Ok) resource_status_ = config_.resources->reset_release(*config_.device, "");
    if (resource_status_ != driver::ResourceStatus::Ok) [[unlikely]] {
      failed_step_ = "reset";
      reset = false;
    }
  } else if (reset && config_.bridge) {
    if (bridge_reset(*config_.bridge, *config_.hub) != BridgeStatus::Ok) [[unlikely]] {
      failed_step_ = "bridge reset";
      reset = false;
    }
  } else if (reset) {
    // Neither a reset line nor a bridge (a 4.2 or 7.1 node without `resets`): a hung engine cannot be stopped, so the reset fails.
    failed_step_ = "no reset";
    reset = false;
  }
  ++statistics_.resets;
  if (!reset) [[unlikely]] {
    ++statistics_.reset_failures;
    return false;
  }
  return restore_state();
}

// --- interrupts (14.3)

bool Vc6V3dDevice::handle_core() {
  __atomic_add_fetch(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  bool mine = false;
  if (__atomic_load_n(&irq_enabled_, __ATOMIC_SEQ_CST)) {
    const uint32_t status = config_.core->read32(reg::kCoreIntSts);
    if (status != 0 && status != 0xFFFFFFFFu) {
      config_.core->write32(reg::kCoreIntClr, status);
      const uint32_t handled = status & core_sources_;
      if (handled) {
        if (handled & core_bit(reg::kCoreIntGmpv, version())) __atomic_add_fetch(&gmp_violations_, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_or(&pending_core_, handled, __ATOMIC_ACQ_REL);
        work_.signal();
        mine = true;
      }
    }
  }
  __atomic_sub_fetch(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  return mine;
}

bool Vc6V3dDevice::handle_hub() {
  __atomic_add_fetch(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  bool mine = false;
  if (__atomic_load_n(&irq_enabled_, __ATOMIC_SEQ_CST)) {
    const uint32_t status = config_.hub->read32(reg::kHubIntSts);
    if (status != 0 && status != 0xFFFFFFFFu) {
      config_.hub->write32(reg::kHubIntClr, status);
      const uint32_t handled = status & hub_sources_;
      if (handled & kHubMmuBits) {
        const MmuFault fault = mmu_->take_fault(handled, widths_.va_bits);
        __atomic_store_n(&fault_address_, fault.address, __ATOMIC_RELAXED);
        __atomic_store_n(&fault_axi_id_, fault.axi_id, __ATOMIC_RELAXED);
        __atomic_store_n(&fault_control_, fault.control, __ATOMIC_RELAXED);
        __atomic_store_n(&fault_status_, handled & kHubMmuBits, __ATOMIC_RELAXED);
        __atomic_add_fetch(&mmu_faults_, 1u, __ATOMIC_RELAXED);
      }
      if (handled & reg::kHubIntGmpv) __atomic_add_fetch(&gmp_violations_, 1u, __ATOMIC_RELAXED);
      if (handled & reg::kHubIntTfuc) {
        __atomic_fetch_or(&pending_hub_, reg::kHubIntTfuc, __ATOMIC_ACQ_REL);
        work_.signal();
      }
      mine = handled != 0;
    }
  }
  __atomic_sub_fetch(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  return mine;
}

bool Vc6V3dDevice::hub_routine(void* context) { return static_cast<Vc6V3dDevice*>(context)->handle_hub(); }
bool Vc6V3dDevice::core_routine(void* context) { return static_cast<Vc6V3dDevice*>(context)->handle_core(); }
bool Vc6V3dDevice::shared_routine(void* context) {
  // 14.3 core step 5: on BCM2711's shared line the hub is looked at when the core had nothing.
  Vc6V3dDevice* device = static_cast<Vc6V3dDevice*>(context);
  return device->handle_core() || device->handle_hub();
}

void Vc6V3dDevice::work_routine(void* context) {
  Vc6V3dDevice* device = static_cast<Vc6V3dDevice*>(context);
  kernel::ScopedMutex guard(device->mutex_);
  if (device->started_) device->service();
}

void Vc6V3dDevice::housekeeping_main(void* context) {
  Vc6V3dDevice* device = static_cast<Vc6V3dDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

void Vc6V3dDevice::service() {
  const uint32_t core = exchange_zero(&pending_core_);
  const uint32_t hub = exchange_zero(&pending_hub_);
  // The order of 14.3: the overflow memory first, then the completions.
  if (core & out_of_memory_bit(version())) handle_out_of_memory();
  if ((core & core_bit(reg::kCoreIntFldone, version())) && q(Queue::Bin).running) finish(Queue::Bin, false, JobError::None);
  if ((core & core_bit(reg::kCoreIntFrdone, version())) && q(Queue::Render).running) finish(Queue::Render, false, JobError::None);
  if ((core & core_bit(reg::kCoreIntCsddone, version())) && q(Queue::Csd).running) finish(Queue::Csd, false, JobError::None);
  if ((hub & reg::kHubIntTfuc) && q(Queue::Tfu).running) finish(Queue::Tfu, false, JobError::None);
  schedule();
}

void Vc6V3dDevice::poll() {
  if (!started()) return;
  // A line that could not be attached: look at the status the routine would have been called for.
  // (polled, both blocks are looked at: there is no level line to call again for the second)
  if (!config_.has_core_line) {
    if (!hub_attached_) {
      (void)handle_core();
      (void)handle_hub();
    }
  } else {
    if (!hub_attached_) (void)handle_hub();
    if (!core_attached_) (void)handle_core();
  }
  (void)work_.pump();
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  check_hangs();
  schedule();
  release_overflow(false);
  if (powered_ && idle() && time_->now_us() - idle_since_us_ >= kAutosuspendUs) {
    if (!power_down()) [[unlikely]] idle_since_us_ = time_->now_us();   // (try again after another idle period)
  }
}

// --- the binner's overflow memory (10.3)

void Vc6V3dDevice::handle_out_of_memory() {
  QueueState& bin = q(Queue::Bin);
  if (!bin.running) {
    ++statistics_.overflow_late;   // the bin job ended before the memory arrived: nothing to give
    return;
  }
  OverflowBlock* slot = nullptr;
  for (OverflowBlock& block : overflow_)
    if (!block.buffer.valid()) {
      slot = &block;
      break;
    }
  if (!slot || map_buffer(kOverflowBlockBytes, &slot->buffer) != BufferError::None) [[unlikely]] {
    ++statistics_.overflow_refused;   // the binner waits; if nothing frees memory the hang check resets the GPU
    return;
  }
  slot->render_fence = bin.jobs[bin.head].render_fence;
  config_.core->write32(reg::kPtbBpoa, slot->buffer.gpu_address);
  config_.core->write32(reg::kPtbBpos, static_cast<uint32_t>(slot->buffer.size));
  ++statistics_.overflow_blocks;
}

void Vc6V3dDevice::release_overflow(bool all) {
  const driver::FenceTimeline& render = q(Queue::Render).timeline;
  for (OverflowBlock& block : overflow_) {
    if (!block.buffer.valid()) continue;
    if (all || render.finished(block.render_fence)) {
      unmap_buffer(block.buffer);
      block.render_fence = 0;
    }
  }
}

// --- buffers (9.4)

bool Vc6V3dDevice::flush_mmu() {
  if (mmu_->flush() != MmuStatus::Ok) [[unlikely]] {
    ++statistics_.mmu_flush_failures;
    return false;
  }
  return true;
}

BufferError Vc6V3dDevice::map_buffer(uint64_t bytes, Vc6V3dBuffer* out) {
  const uint64_t page = config_.cpu_page_bytes;
  if (bytes == 0 || bytes > kGpuSpaceBytes - kPageBytes) [[unlikely]] return BufferError::BadSize;
  const uint64_t size = align_up(bytes, page);
  uint64_t alignment = kPageBytes;
  if (space_->large_pages()) alignment = size >= kSuperPageBytes ? kSuperPageBytes : size >= kBigPageBytes ? kBigPageBytes : kPageBytes;
  if (!out->memory.allocate(*allocator_, size, alignment, driver::DmaZone::Anywhere)) [[unlikely]] return BufferError::OutOfMemory;
  out->memory.clean();   // the zeroes reach memory before the GPU reads it (CREATE_BO: zero-filled)
  uint32_t gpu = 0;
  const Vc6V3dAddressSpace::MapError error = space_->map(out->memory.bus(), size, true, &gpu);
  if (error != Vc6V3dAddressSpace::MapError::None) [[unlikely]] {
    out->memory.release();
    switch (error) {
      case Vc6V3dAddressSpace::MapError::OutOfAddresses: return BufferError::OutOfAddresses;
      case Vc6V3dAddressSpace::MapError::BeyondPhysicalLimit: return BufferError::BeyondPhysicalLimit;
      case Vc6V3dAddressSpace::MapError::BadRange: return BufferError::BadSize;
      default: return BufferError::OutOfMemory;
    }
  }
  // Section 9.3: flushed after every change, except while powered down (the resume reloads the table and flushes).
  if (powered_ && !flush_mmu()) [[unlikely]] {
    (void)space_->unmap(gpu);
    out->memory.release();
    return BufferError::FlushFailed;
  }
  out->gpu_address = gpu;
  out->size = size;
  return BufferError::None;
}

void Vc6V3dDevice::unmap_buffer(Vc6V3dBuffer& buffer) {
  if (!buffer.valid()) return;
  if (space_ && space_->unmap(buffer.gpu_address) && powered_) (void)flush_mmu();
  buffer.memory.release();
  buffer.gpu_address = 0;
  buffer.size = 0;
}

BufferError Vc6V3dDevice::create_buffer(uint64_t bytes, Vc6V3dBuffer* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !space_) [[unlikely]] return BufferError::Stopped;
  return map_buffer(bytes, out);
}

void Vc6V3dDevice::destroy_buffer(Vc6V3dBuffer& buffer) {
  kernel::ScopedMutex guard(mutex_);
  if (!space_) {
    buffer.memory.release();
    buffer.gpu_address = 0;
    buffer.size = 0;
    return;
  }
  unmap_buffer(buffer);
}

bool Vc6V3dDevice::range_mapped(uint32_t address, uint64_t bytes, bool writeable) const {
  if (!space_ || bytes == 0 || bytes > kGpuSpaceBytes - address) return false;
  const uint64_t first = address & ~(kPageBytes - 1), end = uint64_t{address} + bytes;
  for (uint64_t page = first; page < end; page += kPageBytes) {
    const uint32_t entry = space_->entry(static_cast<uint32_t>(page));
    if ((entry & reg::kPteValid) == 0 || (writeable && (entry & reg::kPteWriteable) == 0)) return false;
  }
  return true;
}

// --- queues (10.1)

bool Vc6V3dDevice::idle() const {
  for (const QueueState& s : queues_)
    if (s.count != 0) return false;
  return true;
}

void Vc6V3dDevice::finish(Queue queue, bool failed, JobError error) {
  QueueState& s = q(queue);
  if (s.count == 0) [[unlikely]] return;
  Job& job = s.jobs[s.head];
  if (s.running) {
    s.statistics.busy_us += time_->now_us() - job.started_us;
    job_perfmon_done(job, queue);
  }
  if (failed) {
    s.failed[s.failed_next % kRememberedJobFailures] = FailedJob{job.fence, error};
    ++s.failed_next;
    ++s.statistics.jobs_failed;
  } else {
    ++s.statistics.jobs_done;
  }
  const uint64_t fence = job.fence;
  s.head = (s.head + 1) % kQueueDepth;
  --s.count;
  s.running = false;
  s.timeline.signal(fence, failed);
  if (queue == Queue::Render) release_overflow(false);
  if (idle()) idle_since_us_ = time_->now_us();
}

void Vc6V3dDevice::fail_all(JobError error) {
  for (uint32_t i = 0; i < kQueueCount; ++i) {
    QueueState& s = queues_[i];
    s.running = false;
    while (s.count != 0) finish(static_cast<Queue>(i), true, error);
  }
}

bool Vc6V3dDevice::dependency_state(const Dependency& dep, bool* failed) {
  driver::FenceTimeline& timeline = q(dep.fence.queue).timeline;
  if (!timeline.finished(dep.fence.value)) return false;
  *failed = timeline.wait(dep.fence.value, 0) == driver::FenceStatus::Failed;
  return true;
}

void Vc6V3dDevice::schedule() {
  if (lost_ || !space_) return;
  // The CPU queue first: a CPU job completes at once, so the CSD job of an indirect dispatch can start in the same pass.
  static constexpr Queue kOrder[] = {Queue::Cpu, Queue::Bin, Queue::Render, Queue::Tfu, Queue::Csd, Queue::CacheClean};
  static_assert(sizeof(kOrder) / sizeof(kOrder[0]) == kQueueCount);
  for (const Queue queue : kOrder) {
    QueueState& s = q(queue);
    while (!s.running && s.count != 0) {
      Job& job = s.jobs[s.head];
      bool blocked = false, failed = false;
      for (uint32_t d = 0; d < job.dep_count; ++d) {
        bool dep_failed = false;
        if (!dependency_state(job.deps[d], &dep_failed)) {
          blocked = true;
          break;
        }
        failed |= dep_failed && job.deps[d].propagate;
      }
      if (blocked) break;
      if (failed) {
        finish(queue, true, JobError::DependencyFailed);
        continue;
      }
      if (queue != Queue::Cpu && !power_up()) [[unlikely]] {   // CPU jobs touch memory, not the GPU
        finish(queue, true, JobError::PowerFailed);
        continue;
      }
      if (start_job(queue, job)) break;   // on the hardware; false: it completed in start_job
    }
  }
}

bool Vc6V3dDevice::start_job(Queue queue, Job& job) {
  driver::IRegisterSpace& core = *config_.core;
  driver::IRegisterSpace& hub = *config_.hub;
  const uint32_t v = version();
  QueueState& s = q(queue);
  switch (queue) {
    case Queue::Bin:
      // 10.2 bin job start.
      core.write32(reg::kPtbBpos, 0);
      caches_->invalidate();
      switch_perfmon(job.perfmon);
      if (job.regs[2] != 0) {
        core.write32(reg::kCleCt0qma, job.regs[2]);
        core.write32(reg::kCleCt0qms, job.regs[3]);
      }
      if (job.regs[4] != 0) core.write32(reg::kCleCt0qts, job.regs[4] | reg::kCleCt0qtsEnable);
      core.write32(reg::kCleCt0qba, job.regs[0]);
      core.write32(reg::kCleCt0qea, job.regs[1]);
      break;
    case Queue::Render:
      caches_->invalidate();
      switch_perfmon(job.perfmon);
      core.write32(reg::kCleCt1qba, job.regs[0]);
      core.write32(reg::kCleCt1qea, job.regs[1]);
      break;
    case Queue::Tfu: {
      // 10.4: IIA, IIS, ICA, IUA, IOA, (IOC on 7.1), IOS, COEF0; COEF1-3 on 7.1 or with USECOEF; ICFG with IOC last.
      const uint32_t* r = job.regs;   // icfg, iia, iis, ica, iua, ioa, ios, ioc, coef0-3
      hub.write32(reg::kTfuIia.at(v), r[1]);
      hub.write32(reg::kTfuIis.at(v), r[2]);
      hub.write32(reg::kTfuIca.at(v), r[3]);
      hub.write32(reg::kTfuIua.at(v), r[4]);
      hub.write32(reg::kTfuIoa.at(v), r[5]);
      if (v >= 71) hub.write32(reg::kTfuIoc.at(v), r[7]);
      hub.write32(reg::kTfuIos.at(v), r[6]);
      hub.write32(reg::kTfuCoef0.at(v), r[8]);
      if (v >= 71 || (r[8] & kTfuUseCoefficients) != 0) {
        hub.write32(reg::kTfuCoef1.at(v), r[9]);
        hub.write32(reg::kTfuCoef2.at(v), r[10]);
        hub.write32(reg::kTfuCoef3.at(v), r[11]);
      }
      hub.write32(reg::kTfuIcfg.at(v), r[0] | reg::kTfuIcfg_Ioc.mask());
      break;
    }
    case Queue::Csd: {
      // 10.6: a zero workgroup count would be read as 65536: the job completes at once.
      if ((job.regs[0] >> 16) == 0 || (job.regs[1] >> 16) == 0 || (job.regs[2] >> 16) == 0) {
        finish(queue, false, JobError::None);
        return false;
      }
      caches_->invalidate();
      switch_perfmon(job.perfmon);
      core.write32(reg::kCsdQueuedCfg1.at(v), job.regs[1]);
      core.write32(reg::kCsdQueuedCfg2.at(v), job.regs[2]);
      core.write32(reg::kCsdQueuedCfg3.at(v), job.regs[3]);
      core.write32(reg::kCsdQueuedCfg4.at(v), job.regs[4]);
      core.write32(reg::kCsdQueuedCfg5.at(v), job.regs[5]);
      core.write32(reg::kCsdQueuedCfg6.at(v), job.regs[6]);
      if (v >= 71) core.write32(reg::kCsdQueuedCfg7.at(v), 0);
      core.write32(reg::kCsdQueuedCfg0.at(v), job.regs[0]);
      break;
    }
    case Queue::CacheClean: {
      // 10.5: synchronous, on the CPU.
      const CacheStatus status = caches_->clean();
      if (status != CacheStatus::Ok) [[unlikely]] ++statistics_.cache_clean_timeouts;
      finish(queue, status != CacheStatus::Ok, JobError::CacheCleanTimeout);
      return false;
    }
    case Queue::Cpu: {
      // 17.4: run on the CPU, in queue order.
      const JobError error = run_cpu_job(cpu_jobs_[s.head], uint64_t{job.regs[0]} | uint64_t{job.regs[1]} << 32);
      finish(queue, error != JobError::None, error);
      return false;
    }
  }
  s.running = true;
  job.started_us = job.armed_us = time_->now_us();
  if (queue == Queue::Bin) {
    job.progress[0] = core.read32(reg::kCleCt0ca);
    job.progress[1] = core.read32(reg::kCleCt0ra);
  } else if (queue == Queue::Render) {
    job.progress[0] = core.read32(reg::kCleCt1ca);
    job.progress[1] = core.read32(reg::kCleCt1ra);
  } else if (queue == Queue::Csd) {
    job.progress[0] = core.read32(reg::kCsdCurrentCfg4.at(v));
  }
  return true;
}

// --- hang detection (10.7)

void Vc6V3dDevice::check_hangs() {
  if (!powered_) return;
  const uint64_t now = time_->now_us();
  static constexpr Queue kEngines[] = {Queue::Bin, Queue::Render, Queue::Csd, Queue::Tfu};
  for (Queue queue : kEngines) {
    QueueState& s = q(queue);
    if (!s.running) continue;
    Job& job = s.jobs[s.head];
    if (now - job.armed_us < kJobTimeoutUs) continue;
    uint32_t a = 0, b = 0;
    bool checkable = true;
    if (queue == Queue::Bin) {
      a = config_.core->read32(reg::kCleCt0ca);
      b = config_.core->read32(reg::kCleCt0ra);
    } else if (queue == Queue::Render) {
      a = config_.core->read32(reg::kCleCt1ca);
      b = config_.core->read32(reg::kCleCt1ra);
    } else if (queue == Queue::Csd) {
      a = config_.core->read32(reg::kCsdCurrentCfg4.at(version()));
    } else {
      checkable = false;   // TFU: no progress check
    }
    if (checkable && (a != job.progress[0] || b != job.progress[1])) {
      job.progress[0] = a;
      job.progress[1] = b;
      job.armed_us = now;   // making progress: rearm
      continue;
    }
    hang(queue);
    return;   // (every queue was restarted: the others are looked at again after their new start)
  }
}

void Vc6V3dDevice::hang(Queue guilty) {
  // Stop the guilty job's monitor without capturing; every other running job goes back to the head of its queue and runs again after the reset.
  perfmon_stop(false);
  QueueState& g = q(guilty);
  ++g.statistics.hangs;
  count_client_reset(g.jobs[g.head].client);
  for (uint32_t i = 0; i < kQueueCount; ++i) {
    QueueState& s = queues_[i];
    if (static_cast<Queue>(i) == guilty || !s.running) continue;
    s.running = false;
    ++s.statistics.resubmitted;
  }
  (void)exchange_zero(&pending_core_);
  (void)exchange_zero(&pending_hub_);
  const bool ok = gpu_reset();
  finish(guilty, true, JobError::Hang);
  if (!ok) [[unlikely]] {
    // The GPU did not come back: nothing more can run on it.
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
    irq_off();
    resources_off();
    powered_ = false;
    fail_all(JobError::DeviceLost);
    release_overflow(true);
  }
}

void Vc6V3dDevice::count_client_reset(uint32_t client) {
  ClientResets* free_slot = nullptr;
  for (ClientResets& c : client_resets_) {
    if (c.used && c.client == client) {
      ++c.count;
      return;
    }
    if (!c.used && !free_slot) free_slot = &c;
  }
  if (free_slot) *free_slot = ClientResets{client, 1, true};
}

uint64_t Vc6V3dDevice::reset_count() const {
  kernel::ScopedMutex guard(mutex_);
  return statistics_.resets;
}

uint64_t Vc6V3dDevice::client_reset_count(uint32_t client) const {
  kernel::ScopedMutex guard(mutex_);
  for (const ClientResets& c : client_resets_)
    if (c.used && c.client == client) return c.count;
  return 0;
}

// --- submission

SubmitError Vc6V3dDevice::check_waits(const Vc6V3dWaits& waits) const {
  if (waits.count > kMaxWaits) [[unlikely]] return SubmitError::BadFence;
  for (uint32_t i = 0; i < waits.count; ++i) {
    const Vc6V3dFence& f = waits.fences[i];
    const uint32_t index = static_cast<uint32_t>(f.queue);
    if (index >= kQueueCount || f.value == 0 || f.value > queues_[index].timeline.last_created()) [[unlikely]] return SubmitError::BadFence;
  }
  return SubmitError::None;
}

SubmitError Vc6V3dDevice::check_perfmon(uint32_t id) const {
  if (id == 0) return SubmitError::None;
  bool found = false;
  for (const Perfmon& m : perfmons_) found |= m.id == id;
  if (!found) [[unlikely]] return SubmitError::NoSuchPerfmon;
  if (global_perfmon_ != 0) [[unlikely]] return SubmitError::PerfmonGlobal;
  return SubmitError::None;
}

Vc6V3dDevice::Job& Vc6V3dDevice::enqueue(Queue queue) {
  QueueState& s = q(queue);
  Job& job = s.jobs[(s.head + s.count) % kQueueDepth];
  job = Job{};
  return job;
}

void Vc6V3dDevice::add_common_dependencies(Job& job, bool own_perfmon) {
  if (own_perfmon) {
    // 10.1: wait for every job in flight on every queue.
    for (uint32_t i = 0; i < kQueueCount && job.dep_count < kMaxDependencies; ++i) {
      const driver::FenceTimeline& t = queues_[i].timeline;
      const uint64_t last = t.last_created();
      if (last != 0 && !t.finished(last)) job.deps[job.dep_count++] = Dependency{Vc6V3dFence{static_cast<Queue>(i), last}, false};
    }
  } else if (perfmon_barrier_.valid() && !q(perfmon_barrier_.queue).timeline.finished(perfmon_barrier_.value) && job.dep_count < kMaxDependencies) {
    job.deps[job.dep_count++] = Dependency{perfmon_barrier_, false};
  }
}

SubmitError Vc6V3dDevice::submit_cl(const Vc6V3dClSubmit& in, Vc6V3dSubmitted* out) {
  *out = Vc6V3dSubmitted{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return lost() ? SubmitError::Lost : SubmitError::Stopped;
  const bool has_bin = in.bcl_start != in.bcl_end;
  if ((has_bin && in.bcl_end < in.bcl_start) || in.rcl_end <= in.rcl_start) [[unlikely]] return SubmitError::BadJob;
  if (in.qma != 0 && in.qms == 0) [[unlikely]] return SubmitError::BadJob;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return lost_ ? SubmitError::Lost : SubmitError::Stopped;
  // The CLE reads ahead of its current address (10.2): the list and that much after it must be mapped.
  const uint32_t readahead = features_.cle_readahead;
  if (has_bin && !range_mapped(in.bcl_start, uint64_t{in.bcl_end - in.bcl_start} + readahead, false)) [[unlikely]] return SubmitError::NotMapped;
  if (!range_mapped(in.rcl_start, uint64_t{in.rcl_end - in.rcl_start} + readahead, false)) [[unlikely]] return SubmitError::NotMapped;
  if (in.qma != 0 && !range_mapped(in.qma, in.qms, true)) [[unlikely]] return SubmitError::NotMapped;
  if (in.qts != 0 && !range_mapped(in.qts, kTileStateBytesPerTile, true)) [[unlikely]] return SubmitError::NotMapped;
  SubmitError error = check_waits(in.bin_waits);
  if (error == SubmitError::None) error = check_waits(in.render_waits);
  if (error == SubmitError::None) error = check_perfmon(in.perfmon);
  if (error != SubmitError::None) [[unlikely]] return error;
  if ((has_bin && q(Queue::Bin).count >= kQueueDepth) || q(Queue::Render).count >= kQueueDepth ||
      (in.flush_cache && q(Queue::CacheClean).count >= kQueueDepth)) [[unlikely]]
    return SubmitError::QueueFull;
  const bool own = in.perfmon != 0;
  Job* bin = nullptr;
  if (has_bin) {
    Job& b = enqueue(Queue::Bin);
    b.regs[0] = in.bcl_start;
    b.regs[1] = in.bcl_end;
    b.regs[2] = in.qma;
    b.regs[3] = in.qms;
    b.regs[4] = in.qts;
    b.perfmon = in.perfmon;
    b.client = in.client;
    for (uint32_t i = 0; i < in.bin_waits.count; ++i) b.deps[b.dep_count++] = Dependency{in.bin_waits.fences[i], false};
    add_common_dependencies(b, own);
    b.fence = q(Queue::Bin).timeline.create();
    ++q(Queue::Bin).count;
    out->jobs[out->count++] = Vc6V3dFence{Queue::Bin, b.fence};
    bin = &b;
  }
  Job& r = enqueue(Queue::Render);
  r.regs[0] = in.rcl_start;
  r.regs[1] = in.rcl_end;
  r.perfmon = in.perfmon;
  r.client = in.client;
  for (uint32_t i = 0; i < in.render_waits.count; ++i) r.deps[r.dep_count++] = Dependency{in.render_waits.fences[i], false};
  if (bin) r.deps[r.dep_count++] = Dependency{Vc6V3dFence{Queue::Bin, bin->fence}, true};
  add_common_dependencies(r, own);
  r.fence = q(Queue::Render).timeline.create();
  ++q(Queue::Render).count;
  if (bin) bin->render_fence = r.fence;
  out->jobs[out->count++] = Vc6V3dFence{Queue::Render, r.fence};
  out->last = out->jobs[out->count - 1];
  if (own) perfmon_barrier_ = out->last;
  if (in.flush_cache) {
    Job& c = enqueue(Queue::CacheClean);
    c.client = in.client;
    c.deps[c.dep_count++] = Dependency{Vc6V3dFence{Queue::Render, r.fence}, true};
    add_common_dependencies(c, false);
    c.fence = q(Queue::CacheClean).timeline.create();
    ++q(Queue::CacheClean).count;
    out->jobs[out->count++] = Vc6V3dFence{Queue::CacheClean, c.fence};
    out->last = out->jobs[out->count - 1];
  }
  schedule();
  return SubmitError::None;
}

SubmitError Vc6V3dDevice::submit_tfu(const Vc6V3dTfuSubmit& in, Vc6V3dSubmitted* out) {
  *out = Vc6V3dSubmitted{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return lost() ? SubmitError::Lost : SubmitError::Stopped;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return lost_ ? SubmitError::Lost : SubmitError::Stopped;
  if (!features_.has_tfu) [[unlikely]] return SubmitError::Unsupported;
  const SubmitError error = check_waits(in.waits);
  if (error != SubmitError::None) [[unlikely]] return error;
  if (q(Queue::Tfu).count >= kQueueDepth) [[unlikely]] return SubmitError::QueueFull;
  Job& t = enqueue(Queue::Tfu);
  const uint32_t values[12] = {in.icfg, in.iia, in.iis, in.ica, in.iua, in.ioa, in.ios, in.ioc, in.coef[0], in.coef[1], in.coef[2], in.coef[3]};
  for (uint32_t i = 0; i < 12; ++i) t.regs[i] = values[i];
  t.client = in.client;
  for (uint32_t i = 0; i < in.waits.count; ++i) t.deps[t.dep_count++] = Dependency{in.waits.fences[i], false};
  add_common_dependencies(t, false);
  t.fence = q(Queue::Tfu).timeline.create();
  ++q(Queue::Tfu).count;
  out->jobs[out->count++] = Vc6V3dFence{Queue::Tfu, t.fence};
  out->last = out->jobs[0];
  schedule();
  return SubmitError::None;
}

SubmitError Vc6V3dDevice::submit_csd(const Vc6V3dCsdSubmit& in, Vc6V3dSubmitted* out) {
  *out = Vc6V3dSubmitted{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return lost() ? SubmitError::Lost : SubmitError::Stopped;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return lost_ ? SubmitError::Lost : SubmitError::Stopped;
  if (!features_.has_csd) [[unlikely]] return SubmitError::Unsupported;
  SubmitError error = check_waits(in.waits);
  if (error == SubmitError::None) error = check_perfmon(in.perfmon);
  if (error != SubmitError::None) [[unlikely]] return error;
  if (q(Queue::Csd).count >= kQueueDepth || q(Queue::CacheClean).count >= kQueueDepth) [[unlikely]] return SubmitError::QueueFull;
  const bool own = in.perfmon != 0;
  Job& c = enqueue(Queue::Csd);
  for (uint32_t i = 0; i < 7; ++i) c.regs[i] = in.cfg[i];
  c.perfmon = in.perfmon;
  c.client = in.client;
  for (uint32_t i = 0; i < in.waits.count; ++i) c.deps[c.dep_count++] = Dependency{in.waits.fences[i], false};
  add_common_dependencies(c, own);
  c.fence = q(Queue::Csd).timeline.create();
  ++q(Queue::Csd).count;
  out->jobs[out->count++] = Vc6V3dFence{Queue::Csd, c.fence};
  if (own) perfmon_barrier_ = out->jobs[0];
  // A cache clean always follows a CSD job (10.5, 10.6).
  Job& clean = enqueue(Queue::CacheClean);
  clean.client = in.client;
  clean.deps[clean.dep_count++] = Dependency{Vc6V3dFence{Queue::Csd, c.fence}, true};
  add_common_dependencies(clean, false);
  clean.fence = q(Queue::CacheClean).timeline.create();
  ++q(Queue::CacheClean).count;
  out->jobs[out->count++] = Vc6V3dFence{Queue::CacheClean, clean.fence};
  out->last = out->jobs[1];
  schedule();
  return SubmitError::None;
}

// --- CPU jobs (17.4)

SubmitError Vc6V3dDevice::check_cpu_job(const Vc6V3dCpuSubmit& in) const {
  const uint64_t size = in.buffer ? in.buffer->size : 0;
  auto query_fences_ok = [&]() {
    for (uint32_t i = 0; i < in.count; ++i) {
      const Vc6V3dFence& f = in.queries[i].available;
      const uint32_t index = static_cast<uint32_t>(f.queue);
      if (f.value != 0 && (index >= kQueueCount || f.value > queues_[index].timeline.last_created())) [[unlikely]] return false;
    }
    return true;
  };
  auto perfmons_ok = [&](SubmitError* error) {
    if (in.perfmons_per_query == 0 || in.perfmons_per_query > kMaxQueryPerfmons) [[unlikely]] {
      *error = SubmitError::BadJob;
      return false;
    }
    for (uint32_t i = 0; i < in.count; ++i)
      for (uint32_t m = 0; m < in.perfmons_per_query; ++m) {
        const uint32_t id = in.queries[i].perfmons[m];
        bool found = id == 0;   // 0: no monitor in this place (skipped, as Linux skips an id it cannot find)
        for (const Perfmon& p : perfmons_) found |= p.id != 0 && p.id == id;
        if (!found) [[unlikely]] {
          *error = SubmitError::NoSuchPerfmon;
          return false;
        }
      }
    return true;
  };
  // The bytes one copied query takes at its destination: the values (and the availability word after them).
  const uint32_t element = in.do_64bit ? 8 : 4;
  switch (in.kind) {
    case CpuJobKind::IndirectCsd: {
      if (!in.buffer || !inside(size, in.offset, 3 * 4)) [[unlikely]] return SubmitError::BadJob;
      if (in.workgroup_size == 0 || in.workgroup_size > kMaxWorkgroupSize) [[unlikely]] return SubmitError::BadJob;
      for (const uint32_t word : in.uniform_offsets) {
        if (word == kNoUniformOffset) continue;
        if (!in.second || !inside(in.second->size, uint64_t{word} * 4, 4)) [[unlikely]] return SubmitError::BadJob;
      }
      if (!features_.has_csd) [[unlikely]] return SubmitError::Unsupported;
      SubmitError error = check_waits(in.csd.waits);
      if (error == SubmitError::None) error = check_perfmon(in.csd.perfmon);
      return error;
    }
    case CpuJobKind::TimestampQuery:
      if (!in.buffer || in.count == 0 || in.count > kMaxCpuQueries) [[unlikely]] return SubmitError::BadJob;
      for (uint32_t i = 0; i < in.count; ++i)
        if (!inside(size, in.queries[i].offset, kTimestampBytes)) [[unlikely]] return SubmitError::BadJob;
      return SubmitError::None;
    case CpuJobKind::ResetTimestampQuery:
      if (!in.buffer || !inside(size, in.offset, uint64_t{in.count} * kTimestampBytes)) [[unlikely]] return SubmitError::BadJob;
      return SubmitError::None;
    case CpuJobKind::CopyTimestampQuery: {
      if (!in.buffer || !in.second || in.count > kMaxCpuQueries) [[unlikely]] return SubmitError::BadJob;
      const uint64_t slot = uint64_t{element} * (in.availability_bit ? 2 : 1);
      if (in.count != 0 && !inside(size, in.offset + uint64_t{in.count - 1} * in.stride, slot)) [[unlikely]] return SubmitError::BadJob;
      for (uint32_t i = 0; i < in.count; ++i)
        if (!inside(in.second->size, in.queries[i].offset, kTimestampBytes)) [[unlikely]] return SubmitError::BadJob;
      if (!query_fences_ok()) [[unlikely]] return SubmitError::BadFence;
      return SubmitError::None;
    }
    case CpuJobKind::ResetPerformanceQuery: {
      if (in.count > kMaxCpuQueries) [[unlikely]] return SubmitError::BadJob;
      SubmitError error = SubmitError::None;
      if (!perfmons_ok(&error)) [[unlikely]] return error;
      return SubmitError::None;
    }
    case CpuJobKind::CopyPerformanceQuery: {
      if (!in.buffer || in.count > kMaxCpuQueries) [[unlikely]] return SubmitError::BadJob;
      SubmitError error = SubmitError::None;
      if (!perfmons_ok(&error)) [[unlikely]] return error;
      if (in.counters == 0 || in.counters > in.perfmons_per_query * kMaxPerfmonCounters) [[unlikely]] return SubmitError::BadJob;
      const uint64_t slot = uint64_t{element} * (in.counters + (in.availability_bit ? 1 : 0));
      if (in.count != 0 && !inside(size, in.offset + uint64_t{in.count - 1} * in.stride, slot)) [[unlikely]] return SubmitError::BadJob;
      if (!query_fences_ok()) [[unlikely]] return SubmitError::BadFence;
      return SubmitError::None;
    }
  }
  return SubmitError::BadJob;
}

SubmitError Vc6V3dDevice::submit_cpu(const Vc6V3dCpuSubmit& in, Vc6V3dSubmitted* out) {
  *out = Vc6V3dSubmitted{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return lost() ? SubmitError::Lost : SubmitError::Stopped;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return lost_ ? SubmitError::Lost : SubmitError::Stopped;
  SubmitError error = check_waits(in.waits);
  if (error == SubmitError::None) error = check_cpu_job(in);
  if (error != SubmitError::None) [[unlikely]] return error;
  const bool indirect = in.kind == CpuJobKind::IndirectCsd;
  if (q(Queue::Cpu).count >= kQueueDepth || (indirect && (q(Queue::Csd).count >= kQueueDepth || q(Queue::CacheClean).count >= kQueueDepth)))
      [[unlikely]]
    return SubmitError::QueueFull;

  QueueState& cpu_queue = q(Queue::Cpu);
  const uint32_t slot = (cpu_queue.head + cpu_queue.count) % kQueueDepth;
  Job& c = enqueue(Queue::Cpu);
  cpu_jobs_[slot] = in;
  c.client = in.client;
  for (uint32_t i = 0; i < in.waits.count; ++i) c.deps[c.dep_count++] = Dependency{in.waits.fences[i], false};
  add_common_dependencies(c, false);
  c.fence = cpu_queue.timeline.create();
  ++cpu_queue.count;
  out->jobs[out->count++] = Vc6V3dFence{Queue::Cpu, c.fence};
  out->last = out->jobs[0];
  if (indirect) {
    // The CSD job runs after the CPU job (and fails if it failed); a cache clean follows it (10.6).
    const bool own = in.csd.perfmon != 0;
    Job& d = enqueue(Queue::Csd);
    for (uint32_t i = 0; i < 7; ++i) d.regs[i] = in.csd.cfg[i];
    d.perfmon = in.csd.perfmon;
    d.client = in.client;
    for (uint32_t i = 0; i < in.csd.waits.count; ++i) d.deps[d.dep_count++] = Dependency{in.csd.waits.fences[i], false};
    d.deps[d.dep_count++] = Dependency{Vc6V3dFence{Queue::Cpu, c.fence}, true};
    add_common_dependencies(d, own);
    d.fence = q(Queue::Csd).timeline.create();
    ++q(Queue::Csd).count;
    c.regs[0] = uint32_t(d.fence);
    c.regs[1] = uint32_t(d.fence >> 32);
    out->jobs[out->count++] = Vc6V3dFence{Queue::Csd, d.fence};
    if (own) perfmon_barrier_ = out->jobs[1];
    Job& clean = enqueue(Queue::CacheClean);
    clean.client = in.client;
    clean.deps[clean.dep_count++] = Dependency{Vc6V3dFence{Queue::Csd, d.fence}, true};
    add_common_dependencies(clean, false);
    clean.fence = q(Queue::CacheClean).timeline.create();
    ++q(Queue::CacheClean).count;
    out->jobs[out->count++] = Vc6V3dFence{Queue::CacheClean, clean.fence};
    out->last = out->jobs[2];
  }
  schedule();
  return SubmitError::None;
}

JobError Vc6V3dDevice::run_cpu_job(const Vc6V3dCpuSubmit& in, uint64_t csd_fence) {
  const uint32_t element = in.do_64bit ? 8 : 4;
  switch (in.kind) {
    case CpuJobKind::IndirectCsd: {
      // Find the CSD job that follows (it waits for this one, so it is still queued).
      QueueState& csd = q(Queue::Csd);
      Job* target = nullptr;
      for (uint32_t i = 0; i < csd.count; ++i) {
        Job& j = csd.jobs[(csd.head + i) % kQueueDepth];
        if (j.fence == csd_fence) target = &j;
      }
      if (!target) [[unlikely]] return JobError::BadCpuJob;
      in.buffer->invalidate();
      uint64_t counts[3] = {};
      for (uint32_t i = 0; i < 3; ++i)
        if (!read_le(in.buffer->view(), uint64_t{in.offset} + 4 * i, 4, &counts[i])) [[unlikely]] return JobError::BadCpuJob;
      if (counts[0] > kMaxWorkgroupCount || counts[1] > kMaxWorkgroupCount || counts[2] > kMaxWorkgroupCount) [[unlikely]] return JobError::BadCpuJob;
      // cfg[0..2]: the counts with offset 0. A zero count leaves the CSD job empty: it completes without reaching the hardware (10.6).
      for (uint32_t i = 0; i < 3; ++i) target->regs[i] = uint32_t(counts[i]) << 16;
      if (counts[0] == 0 || counts[1] == 0 || counts[2] == 0) return JobError::None;
      uint32_t cfg4 = 0;
      if (!indirect_cfg4(in.workgroup_size, uint32_t(counts[0]), uint32_t(counts[1]), uint32_t(counts[2]), features_.csd_cfg4_is_batch_count, &cfg4))
          [[unlikely]]
        return JobError::BadCpuJob;
      target->regs[4] = cfg4;
      bool wrote = false;
      for (uint32_t i = 0; i < 3; ++i) {
        if (in.uniform_offsets[i] == kNoUniformOffset) continue;
        if (!write_le(in.second->view(), uint64_t{in.uniform_offsets[i]} * 4, 4, counts[i])) [[unlikely]] return JobError::BadCpuJob;
        wrote = true;
      }
      if (wrote) in.second->clean();
      return JobError::None;
    }
    case CpuJobKind::TimestampQuery: {
      // The time in ns (the time source counts microseconds).
      const uint64_t now_ns = time_->now_us() * 1000;
      for (uint32_t i = 0; i < in.count; ++i)
        if (!write_le(in.buffer->view(), in.queries[i].offset, kTimestampBytes, i == 0 && !in.continuation ? now_ns : 0)) [[unlikely]] return JobError::BadCpuJob;
      in.buffer->clean();
      return JobError::None;
    }
    case CpuJobKind::ResetTimestampQuery: {
      ByteView part;
      if (!in.buffer->view().try_subview(in.offset, uint64_t{in.count} * kTimestampBytes, &part)) [[unlikely]] return JobError::BadCpuJob;
      part.fill(0);
      in.buffer->clean();
      return JobError::None;
    }
    case CpuJobKind::CopyTimestampQuery: {
      in.second->invalidate();
      for (uint32_t i = 0; i < in.count; ++i) {
        const Vc6V3dCpuQuery& query = in.queries[i];
        const bool available = query.signaled || (query.available.valid() && finished(query.available));
        const uint64_t at = uint64_t{in.offset} + uint64_t{i} * in.stride;
        if (available || in.do_partial) {
          uint64_t value = 0;
          if (!read_le(in.second->view(), query.offset, kTimestampBytes, &value)) [[unlikely]] return JobError::BadCpuJob;
          if (!write_le(in.buffer->view(), at, element, value)) [[unlikely]] return JobError::BadCpuJob;
        }
        if (in.availability_bit && !write_le(in.buffer->view(), at + element, element, available ? 1 : 0)) [[unlikely]] return JobError::BadCpuJob;
      }
      in.buffer->clean();
      return JobError::None;
    }
    case CpuJobKind::ResetPerformanceQuery:
      for (uint32_t i = 0; i < in.count; ++i)
        for (uint32_t m = 0; m < in.perfmons_per_query; ++m) {
          const uint32_t id = in.queries[i].perfmons[m];
          if (id == 0) continue;
          if (active_perfmon_ == id) perfmon_stop(false);
          Perfmon* monitor = find_perfmon(id);
          if (!monitor) continue;   // destroyed since the submission: nothing to reset
          for (uint64_t& v : monitor->values) v = 0;
        }
      return JobError::None;
    case CpuJobKind::CopyPerformanceQuery: {
      for (uint32_t i = 0; i < in.count; ++i) {
        const Vc6V3dCpuQuery& query = in.queries[i];
        const bool available = query.signaled || (query.available.valid() && finished(query.available));
        const uint64_t at = uint64_t{in.offset} + uint64_t{i} * in.stride;
        if (available || in.do_partial) {
          // Monitor m's counter j is element m * 32 + j (17.4).
          uint64_t values[kMaxQueryPerfmons * kMaxPerfmonCounters] = {};
          for (uint32_t m = 0; m < in.perfmons_per_query; ++m) {
            const uint32_t id = query.perfmons[m];
            if (id == 0) continue;
            if (active_perfmon_ == id) perfmon_stop(true);
            const Perfmon* monitor = find_perfmon(id);
            if (!monitor) continue;
            for (uint32_t j = 0; j < monitor->count; ++j) values[m * kMaxPerfmonCounters + j] = monitor->values[j];
          }
          for (uint32_t e = 0; e < in.counters; ++e)
            if (!write_le(in.buffer->view(), at + uint64_t{e} * element, element, values[e])) [[unlikely]] return JobError::BadCpuJob;
        }
        if (in.availability_bit && !write_le(in.buffer->view(), at + uint64_t{in.counters} * element, element, available ? 1 : 0)) [[unlikely]]
          return JobError::BadCpuJob;
      }
      in.buffer->clean();
      return JobError::None;
    }
  }
  return JobError::BadCpuJob;
}

bool Vc6V3dDevice::finished(const Vc6V3dFence& fence) const {
  const uint32_t index = static_cast<uint32_t>(fence.queue);
  return index < kQueueCount && queues_[index].timeline.finished(fence.value);
}

uint64_t Vc6V3dDevice::last_fence(Queue queue) const {
  const uint32_t index = static_cast<uint32_t>(queue);
  return index < kQueueCount ? queues_[index].timeline.last_created() : 0;
}

driver::FenceStatus Vc6V3dDevice::wait(const Vc6V3dFence& fence, uint64_t timeout_us) {
  const uint32_t index = static_cast<uint32_t>(fence.queue);
  if (fence.value == 0 || index >= kQueueCount) [[unlikely]] return driver::FenceStatus::Failed;
  driver::FenceTimeline& timeline = queues_[index].timeline;
  if (fence.value > timeline.last_created()) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  for (;;) {
    if (!threaded() || !interrupt_driven()) poll();
    if (timeline.finished(fence.value)) return timeline.wait(fence.value, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    const uint64_t slice = timeout_us - waited < 100 ? timeout_us - waited : 100;
    if (threaded()) (void)timeline.wait(fence.value, slice);
    else time_->delay_us(slice);
    waited += slice;
  }
}

JobError Vc6V3dDevice::job_error(const Vc6V3dFence& fence) const {
  const uint32_t index = static_cast<uint32_t>(fence.queue);
  if (index >= kQueueCount || fence.value == 0) return JobError::None;
  kernel::ScopedMutex guard(mutex_);
  for (const FailedJob& f : queues_[index].failed)
    if (f.fence == fence.value) return f.error;
  return JobError::None;
}

// --- system sleep

bool Vc6V3dDevice::suspend() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) return true;
    __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  }
  bool quiet = false;
  for (uint64_t waited = 0; waited <= kDrainLimitUs && !quiet; waited += 1000) {
    poll();
    {
      kernel::ScopedMutex guard(mutex_);
      quiet = idle();
    }
    if (!quiet) time_->delay_us(1000);
  }
  kernel::ScopedMutex guard(mutex_);
  if (!quiet || (powered_ && !power_down())) [[unlikely]] {
    if (!lost_) __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
    return false;
  }
  return true;
}

void Vc6V3dDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (started_ && !stopping_ && !lost_) __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
}

// --- performance monitors

Vc6V3dDevice::Perfmon* Vc6V3dDevice::find_perfmon(uint32_t id) {
  if (id == 0) return nullptr;
  for (Perfmon& m : perfmons_)
    if (m.id == id) return &m;
  return nullptr;
}

void Vc6V3dDevice::perfmon_start(Perfmon& m) {
  // 5.10: counter n's source in byte n mod 4 of register n / 4 (7 bits on 4.x, 8 on 7.1), then PCTR_EN, PCTR_CLR, OVERFLOW = mask.
  driver::IRegisterSpace& core = *config_.core;
  const uint32_t select_mask = reg::kCounterSourceMask.at(version());
  for (uint32_t r = 0; r * 4 < m.count; ++r) {
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4 && r * 4 + b < m.count; ++b) word |= (m.sources[r * 4 + b] & select_mask) << (8 * b);
    core.write32(reg::kCorePctrSrc + 4 * r, word);
  }
  const uint32_t mask = m.count >= 32 ? 0xFFFFFFFFu : (1u << m.count) - 1;
  core.write32(reg::kCorePctrEn, mask);
  core.write32(reg::kCorePctrClr, mask);
  core.write32(reg::kCoreOverflow, mask);
  active_perfmon_ = m.id;
}

void Vc6V3dDevice::perfmon_capture(Perfmon& m) {
  driver::IRegisterSpace& core = *config_.core;
  for (uint32_t i = 0; i < m.count; ++i) m.values[i] += core.read32(reg::kCorePctr0 + 4 * i);
  const uint32_t mask = m.count >= 32 ? 0xFFFFFFFFu : (1u << m.count) - 1;
  core.write32(reg::kCorePctrClr, mask);
}

void Vc6V3dDevice::perfmon_stop(bool capture) {
  if (active_perfmon_ == 0) return;
  if (powered_) {
    Perfmon* m = find_perfmon(active_perfmon_);
    if (m && capture) perfmon_capture(*m);
    config_.core->write32(reg::kCorePctrEn, 0);
  }
  active_perfmon_ = 0;
}

void Vc6V3dDevice::switch_perfmon(uint32_t job_perfmon) {
  const uint32_t target = global_perfmon_ ? global_perfmon_ : job_perfmon;
  if (target == active_perfmon_) return;
  perfmon_stop(true);
  if (target == 0) return;
  Perfmon* m = find_perfmon(target);
  if (m) perfmon_start(*m);   // (a monitor destroyed after its job was submitted: the job runs uncounted)
}

void Vc6V3dDevice::job_perfmon_done(const Job& job, Queue queue) {
  if (active_perfmon_ == 0 || queue == Queue::Tfu || queue == Queue::CacheClean || !powered_) return;
  // 14.3 step 3: the job's monitor is stopped and captured; the global one is captured and keeps counting.
  if (active_perfmon_ == global_perfmon_) {
    Perfmon* m = find_perfmon(active_perfmon_);
    if (m) perfmon_capture(*m);
  } else if (active_perfmon_ == job.perfmon) {
    perfmon_stop(true);
  }
}

PerfmonError Vc6V3dDevice::perfmon_create(const uint8_t* sources, uint32_t count, uint32_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return PerfmonError::Invalid;
  if (!sources || count == 0 || count > kMaxPerfmonCounters) [[unlikely]] return PerfmonError::Invalid;
  for (uint32_t i = 0; i < count; ++i)
    if (sources[i] >= features_.counter_sources) [[unlikely]] return PerfmonError::Invalid;
  Perfmon* slot = nullptr;
  for (Perfmon& m : perfmons_)
    if (m.id == 0) {
      slot = &m;
      break;
    }
  if (!slot) [[unlikely]] return PerfmonError::Full;
  *slot = Perfmon{};
  slot->id = next_perfmon_id_++;
  if (next_perfmon_id_ == 0) next_perfmon_id_ = 1;
  slot->count = count;
  for (uint32_t i = 0; i < count; ++i) slot->sources[i] = sources[i];
  *id = slot->id;
  return PerfmonError::None;
}

PerfmonError Vc6V3dDevice::perfmon_destroy(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Perfmon* m = find_perfmon(id);
  if (!m) [[unlikely]] return PerfmonError::Invalid;
  if (active_perfmon_ == id) perfmon_stop(false);
  if (global_perfmon_ == id) global_perfmon_ = 0;
  *m = Perfmon{};
  return PerfmonError::None;
}

PerfmonError Vc6V3dDevice::perfmon_values(uint32_t id, uint64_t* out, uint32_t out_count, uint32_t* copied) {
  kernel::ScopedMutex guard(mutex_);
  Perfmon* m = find_perfmon(id);
  if (!m || !out || out_count < m->count) [[unlikely]] return PerfmonError::Invalid;
  if (active_perfmon_ == id && powered_) perfmon_capture(*m);
  for (uint32_t i = 0; i < m->count; ++i) out[i] = m->values[i];
  if (copied) *copied = m->count;
  return PerfmonError::None;
}

PerfmonError Vc6V3dDevice::perfmon_set_global(uint32_t flags, uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if ((flags & ~1u) != 0) [[unlikely]] return PerfmonError::Invalid;
  if (flags & 1u) {
    if (global_perfmon_ == 0) [[unlikely]] return PerfmonError::Invalid;
    if (active_perfmon_ == global_perfmon_) perfmon_stop(true);
    global_perfmon_ = 0;
    return PerfmonError::None;
  }
  if (!find_perfmon(id)) [[unlikely]] return PerfmonError::Invalid;
  if (global_perfmon_ != 0 || active_perfmon_ != 0) [[unlikely]] return PerfmonError::Busy;
  global_perfmon_ = id;
  if (powered_) switch_perfmon(0);
  return PerfmonError::None;
}

PerfmonError Vc6V3dDevice::perfmon_counter(uint32_t index, const char** category, const char** name) const {
  if (!started() || !category || !name) [[unlikely]] return PerfmonError::Invalid;
  const bool v71 = version() >= 71;
  const uint32_t count = v71 ? counters::kSources71Count : counters::kSources42Count;
  if (index >= count) [[unlikely]] return PerfmonError::Invalid;
  const counters::CounterSource& source = v71 ? counters::kSources71[index] : counters::kSources42[index];
  *category = source.category;
  *name = source.name;
  return PerfmonError::None;
}

bool Vc6V3dDevice::read_live_register(LiveRegister which, uint32_t* value) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !value) [[unlikely]] return false;
  if (!power_up()) [[unlikely]] return false;
  switch (which) {
    case LiveRegister::Uifcfg: *value = config_.hub->read32(reg::kHubUifcfg); break;
    case LiveRegister::HubIdent1: *value = config_.hub->read32(reg::kHubIdent1); break;
    case LiveRegister::HubIdent2: *value = config_.hub->read32(reg::kHubIdent2); break;
    case LiveRegister::HubIdent3: *value = config_.hub->read32(reg::kHubIdent3); break;
    case LiveRegister::CoreIdent0: *value = config_.core->read32(reg::kCoreIdent0); break;
    case LiveRegister::CoreIdent1: *value = config_.core->read32(reg::kCoreIdent1); break;
    case LiveRegister::CoreIdent2: *value = config_.core->read32(reg::kCoreIdent2); break;
    default: [[unlikely]] return false;
  }
  if (idle()) idle_since_us_ = time_->now_us();
  return true;
}

bool Vc6V3dDevice::measure_clock(uint64_t* hertz) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || active_perfmon_ != 0 || global_perfmon_ != 0) [[unlikely]] return false;
  if (!power_up()) [[unlikely]] return false;
  // 15.5: the cycle source on counter 0, PCTR_CLR = 1, PCTR_EN = 1, one second, PCTR0.
  driver::IRegisterSpace& core = *config_.core;
  core.write32(reg::kCorePctrSrc, reg::kCounterCycleSource.at(version()));
  core.write32(reg::kCorePctrClr, 1);
  core.write32(reg::kCorePctrEn, 1);
  time_->delay_us(kMeasureClockUs);
  *hertz = core.read32(reg::kCorePctr0);
  core.write32(reg::kCorePctrEn, 0);
  idle_since_us_ = time_->now_us();
  return true;
}

Vc6V3dStatistics Vc6V3dDevice::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  Vc6V3dStatistics s = statistics_;
  for (uint32_t i = 0; i < kQueueCount; ++i) s.queues[i] = queues_[i].statistics;
  s.mmu_faults = __atomic_load_n(&mmu_faults_, __ATOMIC_RELAXED);
  s.gmp_violations = __atomic_load_n(&gmp_violations_, __ATOMIC_RELAXED);
  const uint32_t status = __atomic_load_n(&fault_status_, __ATOMIC_RELAXED);
  s.last_fault.address = __atomic_load_n(&fault_address_, __ATOMIC_RELAXED);
  s.last_fault.axi_id = __atomic_load_n(&fault_axi_id_, __ATOMIC_RELAXED);
  s.last_fault.control = __atomic_load_n(&fault_control_, __ATOMIC_RELAXED);
  s.last_fault.client = axi_client(s.last_fault.axi_id, version());
  s.last_fault.write_violation = (status & reg::kHubIntMmuWrv) != 0;
  s.last_fault.page_invalid = (status & reg::kHubIntMmuPti) != 0;
  s.last_fault.cap_exceeded = (status & reg::kHubIntMmuCap) != 0;
  return s;
}

}  // namespace hardware::vc6_v3d
