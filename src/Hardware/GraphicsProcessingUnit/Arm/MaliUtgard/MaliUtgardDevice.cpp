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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDevice.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::mali_utgard {

namespace {
constexpr uint32_t kGp = static_cast<uint32_t>(Pipe::Gp), kPp = static_cast<uint32_t>(Pipe::Pp);
constexpr uint64_t kQuietWaitUs = 1000;   // suspend's poll step
}  // namespace

const char* submit_error_name(SubmitError error) {
  switch (error) {
    case SubmitError::None: return "none";
    case SubmitError::Stopped: return "stopped";
    case SubmitError::DeviceLost: return "device lost";
    case SubmitError::BadJob: return "bad job";
    case SubmitError::NoAddressSpace: return "no address space";
    case SubmitError::QueueFull: return "queue full";
  }
  return "?";
}

const char* job_failure_name(JobFailure failure) {
  switch (failure) {
    case JobFailure::None: return "none";
    case JobFailure::ProcessorError: return "processor error";
    case JobFailure::MmuFault: return "MMU fault";
    case JobFailure::HeapExhausted: return "tile heap exhausted";
    case JobFailure::Timeout: return "timed out";
    case JobFailure::StartFailed: return "start failed";
    case JobFailure::Dependency: return "GP job failed";
    case JobFailure::PowerFailed: return "power-up failed";
    case JobFailure::Stopped: return "stopped";
  }
  return "?";
}

// --- Window

bool MaliUtgardDevice::Window::bind(driver::IRegisterSpace& inner, uint64_t offset, uint64_t length) {
  if (offset > inner.length() || length > inner.length() - offset) [[unlikely]] return false;
  inner_ = &inner;
  offset_ = offset;
  length_ = length;
  return true;
}

uint64_t MaliUtgardDevice::Window::read(uint64_t offset, uint8_t bytes) {
  if (!inner_ || offset > length_ || bytes > length_ - offset) [[unlikely]] bounds_violation("MaliUtgard window", offset, length_);
  return inner_->read(offset_ + offset, bytes);
}

void MaliUtgardDevice::Window::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!inner_ || offset > length_ || bytes > length_ - offset) [[unlikely]] bounds_violation("MaliUtgard window", offset, length_);
  inner_->write(offset_ + offset, bytes, value);
}

MaliUtgardDevice::Units::Units(driver::ITimeSource& time, Model model)
    : gp(gp_window, time),
      gp_mmu(gp_mmu_window, time),
      pmu(pmu_window, time, model),
      bcast(bcast_window),
      dlbu(dlbu_window),
      pp{{pp_window[0], time}, {pp_window[1], time}, {pp_window[2], time}, {pp_window[3], time},
         {pp_window[4], time}, {pp_window[5], time}, {pp_window[6], time}, {pp_window[7], time}},
      pp_mmu{{pp_mmu_window[0], time}, {pp_mmu_window[1], time}, {pp_mmu_window[2], time}, {pp_mmu_window[3], time},
             {pp_mmu_window[4], time}, {pp_mmu_window[5], time}, {pp_mmu_window[6], time}, {pp_mmu_window[7], time}},
      l2{{l2_window[0], time}, {l2_window[1], time}, {l2_window[2], time}} {}

// --- the fast routines (14). Registers and atomics only.

bool MaliUtgardDevice::enter(MaliUtgardDevice* device) {
  __atomic_fetch_add(&device->routines_inside_, 1u, __ATOMIC_SEQ_CST);
  if (__atomic_load_n(&device->gate_open_, __ATOMIC_SEQ_CST)) return true;
  // Powered off (or being powered off): a powered-off unit must not be read (4.2).
  __atomic_fetch_sub(&device->routines_inside_, 1u, __ATOMIC_SEQ_CST);
  return false;
}

void MaliUtgardDevice::leave(MaliUtgardDevice* device) { __atomic_fetch_sub(&device->routines_inside_, 1u, __ATOMIC_SEQ_CST); }

bool MaliUtgardDevice::gp_routine(void* context) {
  MaliUtgardDevice* device = static_cast<MaliUtgardDevice*>(context);
  if (!enter(device)) return false;
  const GpEvent event = device->units_->gp.handle_interrupt();
  uint32_t bit = 0;
  switch (event) {
    case GpEvent::Done: bit = kEventGpDone; break;
    case GpEvent::OutOfMemory: bit = kEventGpOutOfMemory; break;
    case GpEvent::Failed: bit = kEventGpFailed; break;
    case GpEvent::NotMine: case GpEvent::Partial: break;
  }
  if (bit) {
    __atomic_fetch_or(&device->events_.bits, bit, __ATOMIC_ACQ_REL);
    device->work_.signal();
  }
  leave(device);
  return event != GpEvent::NotMine;
}

bool MaliUtgardDevice::gp_mmu_routine(void* context) {
  MaliUtgardDevice* device = static_cast<MaliUtgardDevice*>(context);
  if (!enter(device)) return false;
  const bool mine = device->units_->gp_mmu.handle_interrupt();
  if (mine) {
    __atomic_fetch_or(&device->events_.mmu_faults, 1u, __ATOMIC_ACQ_REL);
    device->work_.signal();
  }
  leave(device);
  return mine;
}

bool MaliUtgardDevice::pp_routine(void* context) {
  const PpLine* line = static_cast<const PpLine*>(context);
  MaliUtgardDevice* device = line->device;
  if (!enter(device)) return false;
  const PpEvent event = device->units_->pp[line->index].handle_interrupt();
  if (event == PpEvent::Done || event == PpEvent::Failed) {
    __atomic_fetch_or(event == PpEvent::Done ? &device->events_.pp_done : &device->events_.pp_failed, 1u << line->index, __ATOMIC_ACQ_REL);
    device->work_.signal();
  }
  leave(device);
  return event != PpEvent::NotMine;
}

bool MaliUtgardDevice::pp_mmu_routine(void* context) {
  const PpLine* line = static_cast<const PpLine*>(context);
  MaliUtgardDevice* device = line->device;
  if (!enter(device)) return false;
  const bool mine = device->units_->pp_mmu[line->index].handle_interrupt();
  if (mine) {
    __atomic_fetch_or(&device->events_.mmu_faults, 2u << line->index, __ATOMIC_ACQ_REL);
    device->work_.signal();
  }
  leave(device);
  return mine;
}

bool MaliUtgardDevice::pp_merged_routine(void* context) {
  MaliUtgardDevice* device = static_cast<MaliUtgardDevice*>(context);
  if (!enter(device)) return false;
  // 10.6: not ours while no PP job runs; else each PP of the job not yet done, STATUS before INT_STATUS.
  const uint32_t job = __atomic_load_n(&device->pp_job_mask_, __ATOMIC_ACQUIRE);
  const uint32_t finished = __atomic_load_n(&device->events_.pp_done, __ATOMIC_ACQUIRE) | __atomic_load_n(&device->events_.pp_failed, __ATOMIC_ACQUIRE);
  uint32_t done = 0, failed = 0;
  for (uint32_t left = job & ~finished; left != 0; left &= left - 1) {
    const uint32_t index = static_cast<uint32_t>(__builtin_ctz(left));
    const PpEvent event = device->units_->pp[index].poll_merged();
    done |= (event == PpEvent::Done ? 1u : 0u) << index;
    failed |= (event == PpEvent::Failed ? 1u : 0u) << index;
  }
  if (done) __atomic_fetch_or(&device->events_.pp_done, done, __ATOMIC_ACQ_REL);
  if (failed) __atomic_fetch_or(&device->events_.pp_failed, failed, __ATOMIC_ACQ_REL);
  if (done | failed) device->work_.signal();
  leave(device);
  return (done | failed) != 0;
}

bool MaliUtgardDevice::combined_routine(void* context) {
  MaliUtgardDevice* device = static_cast<MaliUtgardDevice*>(context);
  // Every unit's routine on the one line (4.2): each reads its own status and says whether it was its unit.
  bool handled = gp_routine(device);
  handled |= gp_mmu_routine(device);
  for (uint32_t left = device->topology_.pp_mask; left != 0; left &= left - 1) {
    PpLine* line = &device->pp_lines_[__builtin_ctz(left)];
    handled |= pp_routine(line);
    handled |= pp_mmu_routine(line);
  }
  return handled;
}

void MaliUtgardDevice::wait_for_routines() {
  while (__atomic_load_n(&routines_inside_, __ATOMIC_SEQ_CST) != 0) time_->delay_us(1);
}

// --- lines

void MaliUtgardDevice::attach_lines() {
  driver::IInterruptLines* lines = config_.interrupts;
  use_merged_ = topology_.has_broadcast && lines_.pp_broadcast.present && !lines_.combined;
  if (!lines) return;
  if (lines_.combined) {
    combined_attached_ = lines->attach(lines_.gp.number, lines_.gp.level, lines_.gp.active_high, &combined_routine, this, "mali");
    return;
  }
  gp_attached_ = lines_.gp.present && lines->attach(lines_.gp.number, lines_.gp.level, lines_.gp.active_high, &gp_routine, this, "mali-gp");
  gp_mmu_attached_ = lines_.gp_mmu.present && lines->attach(lines_.gp_mmu.number, lines_.gp_mmu.level, lines_.gp_mmu.active_high, &gp_mmu_routine, this, "mali-gpmmu");
  if (use_merged_)
    merged_attached_ = lines->attach(lines_.pp_broadcast.number, lines_.pp_broadcast.level, lines_.pp_broadcast.active_high, &pp_merged_routine, this, "mali-pp");
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    if (!use_merged_ && lines_.pp[i].present)
      pp_attached_[i] = lines->attach(lines_.pp[i].number, lines_.pp[i].level, lines_.pp[i].active_high, &pp_routine, &pp_lines_[i], "mali-pp");
    if (lines_.pp_mmu[i].present)
      pp_mmu_attached_[i] = lines->attach(lines_.pp_mmu[i].number, lines_.pp_mmu[i].level, lines_.pp_mmu[i].active_high, &pp_mmu_routine, &pp_lines_[i], "mali-ppmmu");
  }
}

void MaliUtgardDevice::detach_lines() {
  driver::IInterruptLines* lines = config_.interrupts;
  if (lines) {
    if (combined_attached_) lines->detach(lines_.gp.number, &combined_routine, this);
    if (gp_attached_) lines->detach(lines_.gp.number, &gp_routine, this);
    if (gp_mmu_attached_) lines->detach(lines_.gp_mmu.number, &gp_mmu_routine, this);
    if (merged_attached_) lines->detach(lines_.pp_broadcast.number, &pp_merged_routine, this);
    for (uint32_t i = 0; i < kMaxPp; ++i) {
      if (pp_attached_[i]) lines->detach(lines_.pp[i].number, &pp_routine, &pp_lines_[i]);
      if (pp_mmu_attached_[i]) lines->detach(lines_.pp_mmu[i].number, &pp_mmu_routine, &pp_lines_[i]);
    }
  }
  combined_attached_ = gp_attached_ = gp_mmu_attached_ = merged_attached_ = false;
  for (uint32_t i = 0; i < kMaxPp; ++i) pp_attached_[i] = pp_mmu_attached_[i] = false;
}

void MaliUtgardDevice::poll_unattached() {
  if (lines_.combined) {
    if (!combined_attached_) (void)combined_routine(this);
    return;
  }
  if (!gp_attached_) (void)gp_routine(this);
  if (!gp_mmu_attached_) (void)gp_mmu_routine(this);
  if (use_merged_ && !merged_attached_) (void)pp_merged_routine(this);
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    if (!use_merged_ && !pp_attached_[i]) (void)pp_routine(&pp_lines_[i]);
    if (!pp_mmu_attached_[i]) (void)pp_mmu_routine(&pp_lines_[i]);
  }
}

bool MaliUtgardDevice::interrupt_driven(Pipe pipe) const {
  if (lines_.combined) return combined_attached_;
  if (pipe == Pipe::Gp) return gp_attached_ && gp_mmu_attached_;
  bool all = !use_merged_ || merged_attached_;
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    all &= (use_merged_ || pp_attached_[i]) && pp_mmu_attached_[i];
  }
  return all;
}

// --- bring-up and power (7, 15.1)

bool MaliUtgardDevice::bind_units() {
  driver::IRegisterSpace& region = *config_.region;
  Units& u = *units_;
  const Model model = config_.model;
  bool ok = u.gp_window.bind(region, kGpBase, kGpWindow) && u.gp_mmu_window.bind(region, kGpMmuBase, kMmuWindow);
  if (topology_.has_pmu) ok &= u.pmu_window.bind(region, kPmuBase, kPmuWindow);
  for (uint32_t i = 0; i < kMaxL2; ++i)
    if (topology_.l2_mask >> i & 1u) ok &= u.l2_window[i].bind(region, l2_base(model, i), kL2Window);
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    ok &= u.pp_window[i].bind(region, pp_base(model, i), kPpWindow) && u.pp_mmu_window[i].bind(region, pp_mmu_base(model, i), kMmuWindow);
  }
  if (topology_.has_broadcast) {
    ok &= u.bcast_window.bind(region, kBcastBase, kBcastWindow) && u.dlbu_window.bind(region, kDlbuBase, kDlbuWindow) &&
          u.pp_broadcast_window.bind(region, kPpBroadcastBase, kPpWindow) && u.pp_mmu_broadcast_window.bind(region, kPpMmuBroadcastBase, kMmuWindow);
  }
  return ok;
}

MaliUtgardDevice::StartError MaliUtgardDevice::bring_up() {
  Units& u = *units_;
  // 7.1 step 5: PMU first, then GPMMU, PPMMU0..7, GP, PP0..7, L2 caches, DLBU, BCAST.
  if (topology_.has_pmu && u.pmu.initialize() != MaliUtgardPmu::Status::Ok) [[unlikely]] {
    failed_step_ = "PMU power-up timed out";
    return StartError::PowerUp;
  }
  const uint32_t empty = empty_space_->directory();
  if (u.gp_mmu.initialize(empty) != MmuStatus::Ok) [[unlikely]] {
    failed_step_ = "GP MMU initialisation";
    return StartError::UnitInit;
  }
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    if (u.pp_mmu[__builtin_ctz(left)].initialize(empty) != MmuStatus::Ok) [[unlikely]] {
      failed_step_ = "PP MMU initialisation";
      return StartError::UnitInit;
    }
  }
  if (u.gp.soft_reset() != ProcessorStatus::Ok) [[unlikely]] {
    failed_step_ = "GP soft reset";
    return StartError::UnitInit;
  }
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    if (u.pp[__builtin_ctz(left)].soft_reset() != ProcessorStatus::Ok) [[unlikely]] {
      failed_step_ = "PP soft reset";
      return StartError::UnitInit;
    }
  }
  for (uint32_t i = 0; i < kMaxL2; ++i) {
    if ((topology_.l2_mask >> i & 1u) && u.l2[i].initialize() != MaliUtgardL2Cache::Status::Ok) [[unlikely]] {
      failed_step_ = "L2 cache initialisation";
      return StartError::UnitInit;
    }
  }
  if (topology_.has_broadcast) {
    if (!u.dlbu.initialize(dlbu_page_.bus())) [[unlikely]] {
      failed_step_ = "DLBU initialisation";
      return StartError::UnitInit;
    }
    u.bcast.initialize(topology_.pp_mask);
  }
  pipes_[kGp].loaded = pipes_[kPp].loaded = nullptr;
  __atomic_store_n(&pipes_[kGp].lost, false, __ATOMIC_RELEASE);
  __atomic_store_n(&pipes_[kPp].lost, false, __ATOMIC_RELEASE);
  __atomic_store_n(&events_.bits, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&events_.pp_done, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&events_.pp_failed, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&events_.mmu_faults, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&pp_job_mask_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&gate_open_, true, __ATOMIC_SEQ_CST);
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  program_l2_counters(false);   // (the L2 counters lost their sources with the power)
  return StartError::None;
}

void MaliUtgardDevice::quiesce_units() {
  if (!units_bound_) return;
  Units& u = *units_;
  u.gp.quiesce();
  u.gp_mmu.quiesce();
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    u.pp[i].quiesce();
    u.pp_mmu[i].quiesce();
  }
  if (topology_.has_broadcast) u.bcast.disable();
  __atomic_store_n(&pp_job_mask_, 0u, __ATOMIC_RELEASE);
}

void MaliUtgardDevice::shut_units() {
  // 15.1: no routine may read a unit once its domain is off: close the gate, wait for the ones inside, mask everything, then the PMU (last).
  __atomic_store_n(&gate_open_, false, __ATOMIC_SEQ_CST);
  wait_for_routines();
  if (!units_) return;
  take_l2_counters();   // (what they counted would be lost with the power)
  quiesce_units();
  if (units_bound_) {
    // Every MMU back to its reset state (paging off): none keeps pointing at a directory that is freed while the GPU is down, and a GPU without a PMU
    // meets the next bring-up (and its probe, 7.2) as after power-on.
    (void)units_->gp_mmu.hard_reset();
    for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) (void)units_->pp_mmu[__builtin_ctz(left)].hard_reset();
  }
  if (topology_.has_pmu && units_->pmu_window.length() != 0 &&
      units_->pmu.power_down(MaliUtgardPmu::model_domains(config_.model)) != MaliUtgardPmu::Status::Ok) [[unlikely]]
    ++statistics_.pmu_timeouts;   // (the domains are taken to be off: the resources go off next)
}

void MaliUtgardDevice::power_down() {
  if (powered()) {
    shut_units();
    ++statistics_.power_downs;
  }
  resources_.power_down();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
}

bool MaliUtgardDevice::power_up() {
  if (powered()) return true;
  resource_status_ = resources_.power_up();
  if (resource_status_ != driver::ResourceStatus::Ok) [[unlikely]] {
    failed_step_ = resources_.failed_step();
    ++statistics_.power_up_failures;
    return false;
  }
  if (bring_up() != StartError::None) [[unlikely]] {
    shut_units();   // (the units that came up are quiet again, the domains off)
    resources_.power_down();
    ++statistics_.power_up_failures;
    return false;
  }
  ++statistics_.power_ups;
  return true;
}

void MaliUtgardDevice::abort_start() {
  shut_units();   // (quiets only the units that were bound, powers down the PMU domains if the PMU was reached)
  resources_.power_down();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  units_bound_ = false;
  if (empty_space_) empty_space_->shutdown();
  empty_space_ = UniquePointer<MaliUtgardAddressSpace>();
  flush_directory_.shutdown();
  dlbu_page_.release();
  units_ = UniquePointer<Units>();
  statistics_ = MaliUtgardStatistics{};
}

MaliUtgardDevice::StartError MaliUtgardDevice::start(const Config& config) {
  kernel::ScopedMutex guard(mutex_);
  failed_step_ = "";
  if (started_) [[unlikely]] return StartError::BadConfig;
  if (!config.allocator || !config.time || !config.region || !config.device || config.job_timeout_us == 0) [[unlikely]] {
    failed_step_ = "incomplete configuration";
    return StartError::BadConfig;
  }
  config_ = config;
  allocator_ = config.allocator;
  time_ = config.time;
  lines_ = InterruptMap::from(*config.device);
  topology_ = Topology{};
  topology_.model = config.model;
  topology_.has_pmu = lines_.pmu.present && !lines_.combined;
  resources_.configure(config.resources, *config.device);
  for (uint32_t i = 0; i < kMaxPp; ++i) pp_lines_[i] = PpLine{this, i};
  for (PipeState& pipe : pipes_) {
    pipe.head = pipe.count = 0;
    pipe.running = false;
    pipe.loaded = nullptr;
    pipe.lost = false;
    pipe.failed_next = 0;
  }
  statistics_ = MaliUtgardStatistics{};
  selection_ = CounterSelection{};
  l2_totals_ = L2CounterTotals{};
  busy_open_ = false;
  busy_since_us_ = last_sample_busy_us_ = 0;
  last_sample_us_ = time_->now_us();
  if (config.region->length() < region_bytes_needed(config.model, 0)) [[unlikely]] {
    failed_step_ = discover_error_name(DiscoverError::RegionTooSmall);
    return StartError::Discover;
  }
  units_ = UniquePointer<Units>::make(*allocator_, *time_, config.model);
  if (!units_) [[unlikely]] {
    failed_step_ = "out of memory";
    return StartError::OutOfMemory;
  }
  // 7.1 steps 2-4.
  resource_status_ = resources_.power_up();
  if (resource_status_ != driver::ResourceStatus::Ok) [[unlikely]] {
    failed_step_ = resources_.failed_step();
    abort_start();
    return StartError::Resources;
  }
  // The PMU powers every domain before anything else is read (a powered-off MMU does not answer the probe, 7.2).
  if (topology_.has_pmu) {
    Window& window = units_->pmu_window;
    if (!window.bind(*config.region, kPmuBase, kPmuWindow) || units_->pmu.initialize() != MaliUtgardPmu::Status::Ok) [[unlikely]] {
      failed_step_ = "PMU power-up timed out";
      abort_start();
      return StartError::PowerUp;
    }
  }
  const bool has_pmu = topology_.has_pmu;
  const DiscoverError discovered = discover(*config.region, config.model, lines_, &topology_);
  topology_.has_pmu = has_pmu;
  if (discovered != DiscoverError::None) [[unlikely]] {
    failed_step_ = discover_error_name(discovered);
    abort_start();
    return StartError::Discover;
  }
  units_bound_ = bind_units();
  if (!units_bound_) [[unlikely]] {
    failed_step_ = discover_error_name(DiscoverError::RegionTooSmall);
    abort_start();
    return StartError::Discover;
  }
  // 1.3: the versions must name the products the compatible says.
  Units& u = *units_;
  gp_version_ = u.gp.version();
  pp_version_ = u.pp[__builtin_ctz(topology_.pp_mask)].version();
  const Product gp_product_id = gp_product(decode_version(gp_version_).product_id);
  const Product pp_product_id = pp_product(decode_version(pp_version_).product_id);
  if (gp_product_id == Product::Mali200 || pp_product_id == Product::Mali200) [[unlikely]] {
    // No source gives its unit offsets, MMU or L2 (19), and it has no soft reset (7.5).
    failed_step_ = "Mali-200 is not supported";
    abort_start();
    return StartError::Unsupported;
  }
  if (!products_match(config.model, gp_product_id, pp_product_id)) [[unlikely]] {
    failed_step_ = "the GPU's version registers do not match its compatible";
    abort_start();
    return StartError::Unsupported;
  }
  // Memory: the DLBU working page (7.7, 9.4), the empty space idle MMUs point at (9.1), the fault-flush directory (15.3).
  bool memory = !topology_.has_broadcast || dlbu_page_.allocate(*allocator_, kPageBytes, kPageBytes, driver::DmaZone::Below4G);
  memory = memory && flush_directory_.initialize(*allocator_);
  if (memory) empty_space_ = UniquePointer<MaliUtgardAddressSpace>::make(*allocator_, *allocator_);
  memory = memory && empty_space_ && empty_space_->initialize(config.model, topology_.has_broadcast ? dlbu_page_.bus() : 0);
  if (!memory) [[unlikely]] {
    failed_step_ = "out of memory";
    abort_start();
    return StartError::OutOfMemory;
  }
  const StartError brought = bring_up();
  if (brought != StartError::None) [[unlikely]] {
    abort_start();
    return brought;
  }
  // 15.2: the operating points, if the node has them (scaling stays off, the clock as it is, when the platform refuses the first step).
  const OppTable none;
  const OppTable& points = config.operating_points ? *config.operating_points : none;
  const uint64_t found_hertz = config.resources && points.count != 0 ? config.resources->clock_rate(*config.device, "core") : 0;
  frequency_.configure(config.resources, *config.device, points, found_hertz);
  (void)frequency_.start();   // (false: frequency_scaling() says so; the GPU runs at the clock it has)
  last_sample_us_ = time_->now_us();
  attach_lines();
  (void)work_.start("mali-utgard", &work_routine, this);   // (false: pumped from poll())
  idle_since_us_ = time_->now_us();
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "mali-utgard");
  return StartError::None;
}

void MaliUtgardDevice::stop() {
  if (!started()) return;
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint32_t p = 0; p < 2; ++p) {
      PipeState& pipe = pipes_[p];
      if (pipe.running && powered()) recover(static_cast<Pipe>(p), 0);   // (quiets the pipe whatever the job was doing)
      while (pipe.count != 0) finish_job(static_cast<Pipe>(p), JobFailure::Stopped);
    }
    __atomic_store_n(&started_, false, __ATOMIC_RELEASE);   // (the work routine does nothing from here on)
  }
  detach_lines();
  work_.stop();
  kernel::ScopedMutex guard(mutex_);
  if (powered()) power_down();
  resources_.power_down();
  units_bound_ = false;
  if (empty_space_) empty_space_->shutdown();
  empty_space_ = UniquePointer<MaliUtgardAddressSpace>();
  flush_directory_.shutdown();
  dlbu_page_.release();
  units_ = UniquePointer<Units>();
}

// --- memory

bool MaliUtgardDevice::owns(const MaliUtgardAddressSpace* space) const { return space && space->ready() && space != empty_space_.get(); }

bool MaliUtgardDevice::space_in_use(const MaliUtgardAddressSpace* space) const {
  for (const PipeState& pipe : pipes_)
    for (uint32_t k = 0; k < pipe.count; ++k) {
      const Job& job = pipe.queue[(pipe.head + k) % kJobQueueDepth];
      if (job.space == space || (job.heap && job.heap->space() == space)) return true;
    }
  return false;
}

void MaliUtgardDevice::invalidate(const TouchedPages& touched) {
  if (!powered() || (!touched.many && touched.count == 0)) return;
  // Page-table walks are cached in the L2 (9.3): CLEAR_PAGE for the pages written, CLEAR_ALL for many.
  for (uint32_t i = 0; i < kMaxL2; ++i) {
    if ((topology_.l2_mask >> i & 1u) == 0) continue;
    MaliUtgardL2Cache& l2 = units_->l2[i];
    const MaliUtgardL2Cache::Status status = touched.many ? l2.flush() : l2.invalidate_pages(touched.view());
    if (status != MaliUtgardL2Cache::Status::Ok) [[unlikely]] (void)l2.flush();   // (one more try; every job flushes again before it starts)
  }
}

bool MaliUtgardDevice::create_address_space(UniquePointer<MaliUtgardAddressSpace>* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return false;
  UniquePointer<MaliUtgardAddressSpace> space = UniquePointer<MaliUtgardAddressSpace>::make(*allocator_, *allocator_);
  if (!space || !space->initialize(config_.model, topology_.has_broadcast ? dlbu_page_.bus() : 0)) [[unlikely]] return false;
  *out = util::move(space);
  return true;
}

bool MaliUtgardDevice::point_at_empty(Pipe pipe) {
  Units& u = *units_;
  const uint32_t empty = empty_space_->directory();
  bool ok = true;
  const auto move = [&](MaliUtgardMmu& mmu) {
    if (mmu.switch_to(empty) == MmuStatus::Ok) return;
    mmu.quiesce();
    ok &= mmu.initialize(empty) == MmuStatus::Ok;
  };
  if (pipe == Pipe::Gp) {
    move(u.gp_mmu);
  } else {
    for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) move(u.pp_mmu[__builtin_ctz(left)]);
  }
  pipes_[static_cast<uint32_t>(pipe)].loaded = nullptr;
  return ok;
}

bool MaliUtgardDevice::destroy_address_space(UniquePointer<MaliUtgardAddressSpace>& space) {
  if (!space) return true;
  kernel::ScopedMutex guard(mutex_);
  if (space_in_use(space.get())) return false;
  for (uint32_t p = 0; p < 2; ++p) {
    if (pipes_[p].loaded != space.get()) continue;
    // The MMUs of an idle pipe still point at its directory: give them the empty space before it is freed (9.1).
    if (powered() && !point_at_empty(static_cast<Pipe>(p))) [[unlikely]] lose(static_cast<Pipe>(p));
    pipes_[p].loaded = nullptr;
  }
  space->shutdown();
  space = UniquePointer<MaliUtgardAddressSpace>();
  return true;
}

bool MaliUtgardDevice::create_buffer(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardBuffer* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !owns(&space)) [[unlikely]] return false;
  TouchedPages touched;
  if (!mali_utgard::create_buffer(*allocator_, space, bytes, out, &touched)) [[unlikely]] return false;
  invalidate(touched);
  return true;
}

void MaliUtgardDevice::destroy_buffer(MaliUtgardBuffer& buffer) {
  kernel::ScopedMutex guard(mutex_);
  MaliUtgardAddressSpace* space = buffer.space;
  TouchedPages touched;
  mali_utgard::destroy_buffer(buffer, &touched);
  if (!started_ || !powered()) return;
  invalidate(touched);
  // 9.3: the TLBs of the MMUs the space is loaded on.
  if (pipes_[kGp].loaded == space) units_->gp_mmu.zap();
  if (pipes_[kPp].loaded == space)
    for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) units_->pp_mmu[__builtin_ctz(left)].zap();
}

bool MaliUtgardDevice::create_heap(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardHeap* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !owns(&space)) [[unlikely]] return false;
  TouchedPages touched;
  if (!out->create(*allocator_, space, bytes, &touched)) [[unlikely]] return false;
  invalidate(touched);
  return true;
}

void MaliUtgardDevice::destroy_heap(MaliUtgardHeap& heap) {
  kernel::ScopedMutex guard(mutex_);
  MaliUtgardAddressSpace* space = heap.space();
  TouchedPages touched;
  heap.destroy(&touched);
  if (!started_ || !powered()) return;
  invalidate(touched);
  if (pipes_[kGp].loaded == space) units_->gp_mmu.zap();
}

// --- jobs

uint32_t MaliUtgardDevice::pp_mask_of(uint32_t pp_count) const {
  uint32_t mask = 0;
  for (uint32_t left = topology_.pp_mask; left != 0 && pp_count != 0; left &= left - 1, --pp_count) mask |= left & (0u - left);
  return mask;
}

uint32_t MaliUtgardDevice::pp_l2_mask() const {
  uint32_t mask = 0;
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) mask |= 1u << pp_l2_index(config_.model, static_cast<uint32_t>(__builtin_ctz(left)));
  return mask & topology_.l2_mask;
}

SubmitError MaliUtgardDevice::queue_job(PipeState& pipe, const Job& job, MaliUtgardJobHandle* handle, Pipe which) {
  if (pipe.count >= kJobQueueDepth) return SubmitError::QueueFull;   // (the caller waits for a job and tries again)
  Job& slot = pipe.queue[(pipe.head + pipe.count) % kJobQueueDepth];
  slot = job;
  slot.fence = pipe.timeline.create();   // (under the mutex: fences are handed out in queue order)
  ++pipe.count;
  handle->pipe = which;
  handle->fence = slot.fence;
  return SubmitError::None;
}

SubmitError MaliUtgardDevice::submit_gp(const GpSubmit& submit, MaliUtgardJobHandle* handle) {
  *handle = MaliUtgardJobHandle{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return SubmitError::Stopped;
  Job job;
  job.gp = submit.job;
  job.space = submit.space;
  job.heap = submit.heap;
  if (submit.heap) {
    if (!submit.heap->valid() || submit.heap->space() != submit.space) [[unlikely]] return SubmitError::BadJob;
    job.gp.heap_start = submit.heap->va();
    job.gp.heap_end = submit.heap->va() + submit.heap->size();
  }
  const GpJob& g = job.gp;
  // 10.2 step 1.
  if (g.vs_start > g.vs_end || g.plbu_start > g.plbu_end || g.heap_start > g.heap_end || (g.vs_start == g.vs_end && g.plbu_start == g.plbu_end) ||
      ((g.vs_start | g.vs_end | g.plbu_start | g.plbu_end) & 7u) != 0) [[unlikely]]
    return SubmitError::BadJob;   // (command lists hold 64-bit commands, 9.5)
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return SubmitError::Stopped;
  if (!owns(submit.space)) [[unlikely]] return SubmitError::NoAddressSpace;
  if (pipes_[kGp].lost && !revive(Pipe::Gp)) [[unlikely]] return SubmitError::DeviceLost;
  const SubmitError queued = queue_job(pipes_[kGp], job, handle, Pipe::Gp);
  if (queued == SubmitError::None && !pipes_[kGp].running) start_next(Pipe::Gp);
  return queued;
}

SubmitError MaliUtgardDevice::submit_pp(const PpSubmit& submit, MaliUtgardJobHandle* handle) {
  *handle = MaliUtgardJobHandle{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return SubmitError::Stopped;
  if (submit.pp_count == 0 || submit.pp_count > topology_.pp_count) [[unlikely]] return SubmitError::BadJob;
  if (submit.use_dlbu && (!topology_.has_broadcast || submit.dlbu.plb_va == 0 || (submit.dlbu.plb_va & (kPageBytes - 1)) != 0)) [[unlikely]]
    return SubmitError::BadJob;   // (no DLBU on Mali-400; its PLB is 4 KiB aligned, 9.5)
  if (submit.after_gp > pipes_[kGp].timeline.last_created()) [[unlikely]] return SubmitError::BadJob;
  Job job;
  job.space = submit.space;
  job.frame = submit.frame;
  job.pp_mask = pp_mask_of(submit.pp_count);
  job.use_dlbu = submit.use_dlbu;
  job.dlbu = submit.dlbu;
  job.after_gp = submit.after_gp;
  uint32_t k = 0;
  for (uint32_t left = job.pp_mask; left != 0; left &= left - 1, ++k) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    // 9.5: the fragment stack is 64-byte aligned; each PP needs its tile stream unless the DLBU hands out the tiles.
    if ((submit.stacks[k] & 63u) != 0 || (!submit.use_dlbu && submit.tile_lists[k] == 0)) [[unlikely]] return SubmitError::BadJob;
    job.tile_lists[i] = submit.tile_lists[k];
    job.stacks[i] = submit.stacks[k];
  }
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return SubmitError::Stopped;
  if (!owns(submit.space)) [[unlikely]] return SubmitError::NoAddressSpace;
  if (pipes_[kPp].lost && !revive(Pipe::Pp)) [[unlikely]] return SubmitError::DeviceLost;
  const SubmitError queued = queue_job(pipes_[kPp], job, handle, Pipe::Pp);
  if (queued == SubmitError::None && !pipes_[kPp].running) start_next(Pipe::Pp);
  return queued;
}

bool MaliUtgardDevice::load_space(Pipe pipe, MaliUtgardAddressSpace* space) {
  Units& u = *units_;
  PipeState& state = pipes_[static_cast<uint32_t>(pipe)];
  if (state.loaded == space) {
    // The same space again: ZAP_CACHE alone (vendor driver, 9.3).
    if (pipe == Pipe::Gp) u.gp_mmu.zap();
    else
      for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) u.pp_mmu[__builtin_ctz(left)].zap();
    return true;
  }
  // 9.3: stall, DTE_ADDR, ZAP_CACHE, unstall on every MMU of the pipe (each PP MMU through its own registers: section 6).
  state.loaded = nullptr;
  const uint32_t directory = space->directory();
  if (pipe == Pipe::Gp) {
    if (u.gp_mmu.switch_to(directory) != MmuStatus::Ok) [[unlikely]] return false;
  } else {
    for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1)
      if (u.pp_mmu[__builtin_ctz(left)].switch_to(directory) != MmuStatus::Ok) [[unlikely]] return false;
  }
  state.loaded = space;
  return true;
}

JobFailure MaliUtgardDevice::start_gp(Job& job) {
  Units& u = *units_;
  __atomic_fetch_and(&events_.bits, 0u, __ATOMIC_ACQ_REL);
  __atomic_fetch_and(&events_.mmu_faults, ~1u, __ATOMIC_ACQ_REL);
  // 10.1 steps 2-4: the GP's L2 cache (cache 0), the VM switch, the start.
  if (u.l2[0].flush() != MaliUtgardL2Cache::Status::Ok) [[unlikely]] return JobFailure::StartFailed;
  if (!load_space(Pipe::Gp, job.space)) [[unlikely]] return JobFailure::StartFailed;
  job.counters = selection_.gp;
  if (job.counters.any() && !program_counters(Pipe::Gp, job)) [[unlikely]] return JobFailure::StartFailed;
  const uint32_t backed = job.heap ? job.heap->backed() : 0;
  if (u.gp.start(job.gp, backed) != GpStartError::None) [[unlikely]] return JobFailure::StartFailed;
  return JobFailure::None;
}

JobFailure MaliUtgardDevice::start_pp(Job& job) {
  Units& u = *units_;
  __atomic_store_n(&events_.pp_done, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&events_.pp_failed, 0u, __ATOMIC_RELEASE);
  __atomic_fetch_and(&events_.mmu_faults, 1u, __ATOMIC_ACQ_REL);
  // 10.1 step 2: every L2 cache the PPs read through.
  for (uint32_t left = pp_l2_mask(); left != 0; left &= left - 1)
    if (u.l2[__builtin_ctz(left)].flush() != MaliUtgardL2Cache::Status::Ok) [[unlikely]] return JobFailure::StartFailed;
  if (!load_space(Pipe::Pp, job.space)) [[unlikely]] return JobFailure::StartFailed;
  job.counters = selection_.pp;
  if (job.counters.any() && !program_counters(Pipe::Pp, job)) [[unlikely]] return JobFailure::StartFailed;
  if (!topology_.has_broadcast) {
    // 10.6, Mali-400: each PP by itself.
    for (uint32_t left = job.pp_mask; left != 0; left &= left - 1) {
      const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
      if (u.pp[i].start(job.frame, job.tile_lists[i], job.stacks[i]) != ProcessorStatus::Ok) [[unlikely]] return JobFailure::StartFailed;
    }
    __atomic_store_n(&pp_job_mask_, job.pp_mask, __ATOMIC_RELEASE);
    return JobFailure::None;
  }
  // 10.6, Mali-450: through the broadcast unit.
  PpFrame frame = job.frame;
  if (job.use_dlbu) {
    if (!u.dlbu.configure(job.dlbu, job.pp_mask)) [[unlikely]] return JobFailure::StartFailed;
    frame.frame[kPpFrameWordTileList] = kDlbuPageVa;
  } else {
    u.dlbu.unused();
  }
  u.bcast.select_pps(job.pp_mask);
  for (uint32_t left = job.pp_mask; left != 0; left &= left - 1)
    if (u.pp[__builtin_ctz(left)].wait_soft_reset() != ProcessorStatus::Ok) [[unlikely]] return JobFailure::StartFailed;
  MaliUtgardPp::write_frame(u.pp_broadcast_window, frame);
  for (uint32_t left = job.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    u.pp[i].write_own_words(job.use_dlbu ? 0 : job.tile_lists[i], job.stacks[i]);
    u.pp[i].job_started();
  }
  MaliUtgardPp::start_rendering(u.pp_broadcast_window);
  // (after the start: the merged routine takes an idle PP of the job as done)
  __atomic_store_n(&pp_job_mask_, job.pp_mask, __ATOMIC_RELEASE);
  return JobFailure::None;
}

void MaliUtgardDevice::start_next(Pipe pipe) {
  PipeState& state = pipes_[static_cast<uint32_t>(pipe)];
  while (state.count != 0 && !state.running) {
    Job& job = state.queue[state.head];
    if (state.lost) [[unlikely]] {
      finish_job(pipe, JobFailure::Stopped);   // the pipe could not be reset: nothing more runs on it until a power cycle
      continue;
    }
    if (pipe == Pipe::Pp && job.after_gp != 0) {
      // 10.1 step 1: the GP job of the frame first; its failure is this job's.
      driver::FenceTimeline& gp = pipes_[kGp].timeline;
      if (!gp.finished(job.after_gp)) return;
      if (gp.wait(job.after_gp, 0) == driver::FenceStatus::Failed) {
        finish_job(pipe, JobFailure::Dependency);
        continue;
      }
    }
    if (!powered() && !power_up()) [[unlikely]] {
      finish_job(pipe, JobFailure::PowerFailed);
      continue;
    }
    const JobFailure failure = pipe == Pipe::Gp ? start_gp(job) : start_pp(job);
    if (failure != JobFailure::None) [[unlikely]] {
      collect_counters(pipe, job, false);
      recover(pipe, 0);
      finish_job(pipe, failure);
      continue;
    }
    state.running = true;
    state.started_us = time_->now_us();
  }
  note_busy();
  if (!pipes_[kGp].running && !pipes_[kPp].running && pipes_[kGp].count == 0 && pipes_[kPp].count == 0) idle_since_us_ = time_->now_us();
  // A GP job that ended (well or not) may be what the PP queue waits for.
  if (pipe == Pipe::Gp && !pipes_[kPp].running && pipes_[kPp].count != 0) start_next(Pipe::Pp);
}

void MaliUtgardDevice::finish_job(Pipe pipe, JobFailure failure) {
  const uint32_t p = static_cast<uint32_t>(pipe);
  PipeState& state = pipes_[p];
  const Job& job = state.queue[state.head];
  const uint64_t fence = job.fence;
  if (state.running) statistics_.busy_us[p] += time_->now_us() - state.started_us;
  if (failure != JobFailure::None) {
    state.failed[state.failed_next % kRememberedFailures] = FailedJob{fence, failure};
    ++state.failed_next;
    ++statistics_.jobs_failed[p];
  } else {
    ++statistics_.jobs_done[p];
  }
  state.head = (state.head + 1) % kJobQueueDepth;
  --state.count;
  state.running = false;
  note_busy();
  state.timeline.signal(fence, failure != JobFailure::None);
}

void MaliUtgardDevice::after_success(Pipe pipe, const Job& job) {
  Units& u = *units_;
  // 10.1: the asynchronous soft reset, waited for before the next start.
  if (pipe == Pipe::Gp) {
    u.gp.start_soft_reset();
    return;
  }
  __atomic_store_n(&pp_job_mask_, 0u, __ATOMIC_RELEASE);
  if (topology_.has_broadcast) {
    // 7.5: once through the PP broadcast region (BROADCAST_MASK still selects the job's PPs), waited for on each PP.
    MaliUtgardPp::issue_soft_reset(u.pp_broadcast_window);
    for (uint32_t left = job.pp_mask; left != 0; left &= left - 1) u.pp[__builtin_ctz(left)].soft_reset_issued();
  } else {
    for (uint32_t left = job.pp_mask; left != 0; left &= left - 1) u.pp[__builtin_ctz(left)].start_soft_reset();
  }
}

bool MaliUtgardDevice::grow_heap(Job& job) {
  MaliUtgardHeap* heap = job.heap;
  Units& u = *units_;
  if (!heap) return false;   // a fixed heap cannot grow
  const uint32_t end = u.gp.heap_end();
  if (end < heap->va()) [[unlikely]] return false;
  HeapGrowth growth;
  if (!plan_heap_growth(end - heap->va(), heap->backed(), heap->size(), &growth)) return false;   // fully backed and used up (10.5)
  if (growth.grow) {
    TouchedPages touched;
    if (!heap->grow_to(growth.backed_bytes, &touched)) return false;   // no memory: the job fails
    invalidate(touched);
    ++statistics_.heap_growths;
  }
  // 10.5 step 1 (before the PLBU resumes): the GP's L2 cache and the GP MMU's TLB.
  if (u.l2[0].flush() != MaliUtgardL2Cache::Status::Ok) [[unlikely]] return false;
  u.gp_mmu.zap();
  return u.gp.resume_heap(heap->va(), heap->backed());
}

void MaliUtgardDevice::service_gp() {
  PipeState& state = pipes_[kGp];
  if (!state.running) return;
  const uint32_t faults = __atomic_fetch_and(&events_.mmu_faults, ~1u, __ATOMIC_ACQ_REL) & 1u;
  const uint32_t bits = __atomic_exchange_n(&events_.bits, 0u, __ATOMIC_ACQ_REL);
  Job& job = state.queue[state.head];
  if (faults) {
    ++statistics_.mmu_faults;
    collect_counters(Pipe::Gp, job, true);
    recover(Pipe::Gp, faults);
    finish_job(Pipe::Gp, JobFailure::MmuFault);
  } else if (bits & kEventGpFailed) {
    collect_counters(Pipe::Gp, job, true);
    recover(Pipe::Gp, 0);
    finish_job(Pipe::Gp, JobFailure::ProcessorError);
  } else if (bits & kEventGpOutOfMemory) {
    if (grow_heap(job)) return;   // the PLBU resumes; the job keeps running
    collect_counters(Pipe::Gp, job, true);
    recover(Pipe::Gp, 0);
    finish_job(Pipe::Gp, JobFailure::HeapExhausted);
  } else if (bits & kEventGpDone) {
    collect_counters(Pipe::Gp, job, true);   // (before the soft reset)
    after_success(Pipe::Gp, job);
    finish_job(Pipe::Gp, JobFailure::None);
  } else {
    return;
  }
  start_next(Pipe::Gp);
}

void MaliUtgardDevice::service_pp() {
  PipeState& state = pipes_[kPp];
  if (!state.running) return;
  Job& job = state.queue[state.head];
  const uint32_t faults = (__atomic_fetch_and(&events_.mmu_faults, 1u, __ATOMIC_ACQ_REL) >> 1) & topology_.pp_mask;
  const uint32_t failed = __atomic_load_n(&events_.pp_failed, __ATOMIC_ACQUIRE) & job.pp_mask;
  const uint32_t done = __atomic_load_n(&events_.pp_done, __ATOMIC_ACQUIRE) & job.pp_mask;
  if (faults) {
    ++statistics_.mmu_faults;
    collect_counters(Pipe::Pp, job, true);
    recover(Pipe::Pp, faults << 1);
    finish_job(Pipe::Pp, JobFailure::MmuFault);
  } else if (failed) {
    // (the other PPs of the job are stopped by the recovery: the job has failed anyway)
    collect_counters(Pipe::Pp, job, true);
    recover(Pipe::Pp, 0);
    finish_job(Pipe::Pp, JobFailure::ProcessorError);
  } else if (done == job.pp_mask) {
    collect_counters(Pipe::Pp, job, true);   // (before the soft reset)
    after_success(Pipe::Pp, job);
    finish_job(Pipe::Pp, JobFailure::None);
  } else {
    return;
  }
  start_next(Pipe::Pp);
}

void MaliUtgardDevice::service() {
  if (!started_ || !powered()) return;
  service_gp();
  service_pp();
}

// --- performance counters (5.1, 5.2, 5.4)

bool MaliUtgardDevice::program_counters(Pipe pipe, Job& job) {
  Units& u = *units_;
  // A soft reset after the last job is waited for first (the counters are written to an idle processor; the start would wait for it anyway).
  if (pipe == Pipe::Gp) {
    if (u.gp.wait_soft_reset() != ProcessorStatus::Ok) [[unlikely]] return false;
    MaliUtgardProcessorCounters(u.gp_window, CounterUnit::Gp).program(job.counters);
    return true;
  }
  for (uint32_t left = job.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    if (u.pp[i].wait_soft_reset() != ProcessorStatus::Ok) [[unlikely]] return false;
    MaliUtgardProcessorCounters(u.pp_window[i], CounterUnit::Pp).program(job.counters);
  }
  return true;
}

void MaliUtgardDevice::collect_counters(Pipe pipe, const Job& job, bool remember) {
  if (!job.counters.any() || !units_bound_ || !powered()) return;
  Units& u = *units_;
  JobCounterValues values;
  values.fence = job.fence;
  values.events = job.counters;
  if (pipe == Pipe::Gp) {
    MaliUtgardProcessorCounters counters(u.gp_window, CounterUnit::Gp);
    counters.read(job.counters, values.value);
    counters.switch_off(job.counters);
  } else {
    values.pp_mask = job.pp_mask;
    for (uint32_t left = job.pp_mask; left != 0; left &= left - 1) {
      const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
      MaliUtgardProcessorCounters counters(u.pp_window[i], CounterUnit::Pp);
      counters.read(job.counters, values.per_pp[i]);
      counters.switch_off(job.counters);
      values.value[0] += values.per_pp[i][0];
      values.value[1] += values.per_pp[i][1];
    }
  }
  if (!remember) return;
  PipeState& state = pipes_[static_cast<uint32_t>(pipe)];
  state.counted[state.counted_next % kRememberedCounters] = values;
  ++state.counted_next;
}

void MaliUtgardDevice::program_l2_counters(bool force) {
  if ((!force && !selection_.l2.any()) || !units_bound_) return;
  for (uint32_t left = topology_.l2_mask; left != 0; left &= left - 1) MaliUtgardL2Counters(units_->l2_window[__builtin_ctz(left)]).program(selection_.l2);
}

void MaliUtgardDevice::take_l2_counters() {
  if (!selection_.l2.any() || !units_bound_ || !powered()) return;
  for (uint32_t left = topology_.l2_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    uint32_t taken[2];
    MaliUtgardL2Counters(units_->l2_window[i]).take(selection_.l2, taken);
    l2_totals_.value[i][0] += taken[0];
    l2_totals_.value[i][1] += taken[1];
  }
}

bool MaliUtgardDevice::set_counters(const CounterSelection& selection) {
  if (!counter_selection_valid(selection)) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return false;
  const bool l2_was_on = selection_.l2.any();
  selection_ = selection;
  l2_totals_ = L2CounterTotals{};
  l2_totals_.events = selection.l2;
  l2_totals_.l2_mask = topology_.l2_mask;
  // The L2 sources now (all off is written too when some were on before); GP and PP from their next job on.
  if (powered()) program_l2_counters(l2_was_on);
  return true;
}

CounterSelection MaliUtgardDevice::counters() const {
  kernel::ScopedMutex guard(mutex_);
  return selection_;
}

bool MaliUtgardDevice::job_counters(const MaliUtgardJobHandle& handle, JobCounterValues* out) const {
  if (handle.fence == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  const PipeState& state = pipes_[static_cast<uint32_t>(handle.pipe)];
  // The newest record of that job (a job run again after a timeout has one per run).
  const uint32_t kept = state.counted_next < kRememberedCounters ? state.counted_next : kRememberedCounters;
  for (uint32_t back = 1; back <= kept; ++back) {
    const JobCounterValues& values = state.counted[(state.counted_next - back) % kRememberedCounters];
    if (values.fence != handle.fence) continue;
    *out = values;
    return true;
  }
  return false;
}

L2CounterTotals MaliUtgardDevice::l2_counters() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) take_l2_counters();
  return l2_totals_;
}

// --- frequency scaling (15.2)

void MaliUtgardDevice::note_busy() {
  const bool busy = pipes_[kGp].running || pipes_[kPp].running;
  const uint64_t now = time_->now_us();
  if (busy_open_) statistics_.gpu_busy_us += now - busy_since_us_;
  busy_open_ = busy;
  busy_since_us_ = now;
}

void MaliUtgardDevice::check_frequency() {
  const uint64_t now = time_->now_us();
  if (!frequency_.enabled() || !powered()) {
    // (no samples while the GPU is off: the next window starts when it is on again)
    last_sample_us_ = now;
    note_busy();
    last_sample_busy_us_ = statistics_.gpu_busy_us;
    return;
  }
  if (now - last_sample_us_ < config_.frequency_sample_us) return;
  note_busy();
  (void)frequency_.sample(statistics_.gpu_busy_us - last_sample_busy_us_, now - last_sample_us_);
  last_sample_us_ = now;
  last_sample_busy_us_ = statistics_.gpu_busy_us;
}

bool MaliUtgardDevice::frequency_scaling() const {
  kernel::ScopedMutex guard(mutex_);
  return started_ && frequency_.enabled();
}

uint64_t MaliUtgardDevice::frequency_hertz() const {
  kernel::ScopedMutex guard(mutex_);
  return frequency_.current_hertz();
}

void MaliUtgardDevice::set_frequency_cap(uint32_t highest) {
  kernel::ScopedMutex guard(mutex_);
  frequency_.set_cap(highest);
}

MaliUtgardFrequency::Statistics MaliUtgardDevice::frequency_statistics() const {
  kernel::ScopedMutex guard(mutex_);
  return frequency_.statistics();
}

// --- recovery (15.3)

bool MaliUtgardDevice::recover_gp(bool vendor, bool mmu_faulted) {
  Units& u = *units_;
  const uint32_t empty = empty_space_->directory();
  u.gp.quiesce();   // step 2
  const bool page_fault = u.gp_mmu.page_fault_active();
  const bool faulting = mmu_faulted || page_fault;
  if (vendor && page_fault) {
    // (Only for the page-fault state: a read bus error leaves the MMU translating, and it is simply reset below.)
    // Vendor steps 1-3: stop the bus, let the master's accesses finish against the dummy page.
    u.gp.request_bus_stop();
    u.gp_mmu.release_fault(flush_directory_.directory());
  }
  bool ok = u.gp.hard_reset() == ProcessorStatus::Ok;   // step 3
  // Step 5 (vendor step 5): the MMU that faulted, back on the empty space.
  if (faulting || u.gp_mmu.page_fault_active()) {
    u.gp_mmu.quiesce();
    ok &= u.gp_mmu.initialize(empty) == MmuStatus::Ok;
  }
  return ok;
}

bool MaliUtgardDevice::recover_pp(bool vendor, uint32_t pp_mmu_faults) {
  Units& u = *units_;
  const uint32_t empty = empty_space_->directory();
  // Step 2: every PP masked, the merged interrupt silenced (written to BCAST, not to the PP broadcast base: 15.3, Linux quirk).
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) u.pp[__builtin_ctz(left)].quiesce();
  __atomic_store_n(&pp_job_mask_, 0u, __ATOMIC_RELEASE);
  if (topology_.has_broadcast) u.bcast.disable();
  uint32_t faulting = 0;
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    faulting |= ((pp_mmu_faults >> i & 1u) | (u.pp_mmu[i].page_fault_active() ? 1u : 0u)) << i;
  }
  if (vendor) {
    for (uint32_t left = faulting; left != 0; left &= left - 1) {
      const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
      if (!u.pp_mmu[i].page_fault_active()) continue;   // (a read bus error: reset only)
      u.pp[i].request_bus_stop();
      u.pp_mmu[i].release_fault(flush_directory_.directory());
    }
  }
  // Step 3: every present PP, not only those of the job, each by itself (with the BCAST off, vendor step 4).
  bool ok = true;
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) ok &= u.pp[__builtin_ctz(left)].hard_reset() == ProcessorStatus::Ok;
  if (topology_.has_broadcast) u.bcast.initialize(topology_.pp_mask);   // step 4
  // Step 5, each PP MMU through its own registers (section 6).
  for (uint32_t left = topology_.pp_mask; left != 0; left &= left - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(left));
    if ((faulting >> i & 1u) == 0 && !u.pp_mmu[i].page_fault_active()) continue;
    u.pp_mmu[i].quiesce();
    ok &= u.pp_mmu[i].initialize(empty) == MmuStatus::Ok;
  }
  return ok;
}

void MaliUtgardDevice::recover(Pipe pipe, uint32_t mmu_faults) {
  ++statistics_.recoveries;
  const bool vendor = config_.recovery == Recovery::Vendor && mmu_faults != 0;
  const bool ok = pipe == Pipe::Gp ? recover_gp(vendor, (mmu_faults & 1u) != 0) : recover_pp(vendor, mmu_faults >> 1);
  pipes_[static_cast<uint32_t>(pipe)].loaded = nullptr;   // step 6: the next job switches every MMU again
  if (!ok) [[unlikely]] {
    ++statistics_.failed_recoveries;
    __atomic_store_n(&pipes_[static_cast<uint32_t>(pipe)].lost, true, __ATOMIC_RELEASE);
  }
}

bool MaliUtgardDevice::revive(Pipe pipe) {
  // A pipe that could not be reset gets a full power cycle (15.1, section 7 again), but only while the other pipe has nothing to do.
  const PipeState& other = pipes_[pipe == Pipe::Gp ? kPp : kGp];
  if (other.running || other.count != 0) return false;
  power_down();
  return power_up();
}

void MaliUtgardDevice::lose(Pipe pipe) { __atomic_store_n(&pipes_[static_cast<uint32_t>(pipe)].lost, true, __ATOMIC_RELEASE); }

void MaliUtgardDevice::check_timeouts() {
  for (uint32_t p = 0; p < 2; ++p) {
    PipeState& state = pipes_[p];
    if (!state.running || time_->now_us() - state.started_us < config_.job_timeout_us) continue;
    // Step 1: perhaps it has finished and its interrupt is pending. Look at every unit's status as the routines would, then once more.
    // (the routines take no lock: calling them here, under the mutex, is what an interrupt would do)
    const uint64_t fence = state.queue[state.head].fence;
    (void)combined_routine(this);
    if (use_merged_) (void)pp_merged_routine(this);
    service();
    if (!state.running || state.queue[state.head].fence != fence || time_->now_us() - state.started_us < config_.job_timeout_us) continue;
    ++statistics_.timeouts;
    collect_counters(static_cast<Pipe>(p), state.queue[state.head], true);   // (what the run counted before it hung)
    recover(static_cast<Pipe>(p), __atomic_fetch_and(&events_.mmu_faults, p == kGp ? ~1u : 1u, __ATOMIC_ACQ_REL) & (p == kGp ? 1u : ~1u));
    Job& job = state.queue[state.head];
    if (job.hangs < config_.hang_limit && !state.lost) {
      // Step 7: run it again.
      ++job.hangs;
      ++statistics_.resubmissions;
      statistics_.busy_us[p] += time_->now_us() - state.started_us;
      state.running = false;
    } else {
      finish_job(static_cast<Pipe>(p), JobFailure::Timeout);
    }
    start_next(static_cast<Pipe>(p));
  }
}

void MaliUtgardDevice::check_idle() {
  if (!powered() || config_.autosuspend_us == 0) return;
  for (const PipeState& pipe : pipes_)
    if (pipe.running || pipe.count != 0) return;
  // 15.1: 200 ms idle (never with jobs in flight).
  if (time_->now_us() - idle_since_us_ >= config_.autosuspend_us) power_down();
}

void MaliUtgardDevice::poll() {
  if (!started()) return;
  poll_unattached();
  (void)work_.pump();
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  service();
  check_timeouts();
  check_idle();
  check_frequency();
}

void MaliUtgardDevice::work_routine(void* context) {
  MaliUtgardDevice* device = static_cast<MaliUtgardDevice*>(context);
  kernel::ScopedMutex guard(device->mutex_);
  device->service();
}

void MaliUtgardDevice::housekeeping_main(void* context) {
  MaliUtgardDevice* device = static_cast<MaliUtgardDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

driver::FenceStatus MaliUtgardDevice::wait(const MaliUtgardJobHandle& handle, uint64_t timeout_us) {
  if (handle.fence == 0) [[unlikely]] return driver::FenceStatus::Failed;
  driver::FenceTimeline& timeline = pipes_[static_cast<uint32_t>(handle.pipe)].timeline;
  uint64_t waited = 0;
  for (;;) {
    if (!threaded()) poll();
    if (timeline.finished(handle.fence)) return timeline.wait(handle.fence, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    const uint64_t left = timeout_us - waited;
    if (threaded()) {
      // (the housekeeping thread and the work thread do the work; this thread only sleeps)
      const uint64_t slice = left < kHousekeepingUs ? left : kHousekeepingUs;
      (void)timeline.wait(handle.fence, slice);
      waited += slice;
    } else {
      const uint64_t slice = left < kQuietWaitUs ? left : kQuietWaitUs;
      time_->delay_us(slice);
      waited += slice;
    }
  }
}

JobFailure MaliUtgardDevice::failure(const MaliUtgardJobHandle& handle) const {
  if (handle.fence == 0) return JobFailure::None;
  kernel::ScopedMutex guard(mutex_);
  for (const FailedJob& failed : pipes_[static_cast<uint32_t>(handle.pipe)].failed)
    if (failed.fence == handle.fence) return failed.failure;
  return JobFailure::None;
}

// --- power (15.1)

bool MaliUtgardDevice::suspend() {
  if (!started()) return true;
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  // Every queued job finishes or runs into its timeout (and its resubmissions): bounded, with a margin.
  const uint64_t limit = (kJobQueueDepth + 1) * (config_.hang_limit + 1) * (config_.job_timeout_us + 100'000);
  bool quiet = false;
  for (uint64_t waited = 0; waited <= limit; waited += kQuietWaitUs) {
    poll();
    {
      kernel::ScopedMutex guard(mutex_);
      quiet = pipes_[kGp].count == 0 && pipes_[kPp].count == 0;
    }
    if (quiet) break;
    time_->delay_us(kQuietWaitUs);
  }
  if (!quiet) [[unlikely]] {
    __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
    return false;
  }
  kernel::ScopedMutex guard(mutex_);
  if (powered()) power_down();
  return true;
}

bool MaliUtgardDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_) return true;
  // 15.1: section 7 again.
  if (!power_up()) [[unlikely]] return false;
  idle_since_us_ = time_->now_us();
  __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
  return true;
}

MaliUtgardStatistics MaliUtgardDevice::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  return statistics_;
}

MmuFault MaliUtgardDevice::last_fault(uint32_t mmu) const {
  kernel::ScopedMutex guard(mutex_);
  if (!units_) return MmuFault{};
  if (mmu == 0) return units_->gp_mmu.last_fault();
  return mmu <= kMaxPp ? units_->pp_mmu[mmu - 1].last_fault() : MmuFault{};
}

}  // namespace hardware::mali_utgard
