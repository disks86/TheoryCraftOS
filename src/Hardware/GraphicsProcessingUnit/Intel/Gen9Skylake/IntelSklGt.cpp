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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_skl {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {

// The CPU's view of a DMA buffer as dwords. Safe: DmaBuffer memory is at least cache-line aligned (page aligned here), its size a
// multiple of that alignment, and the view lives no longer than the buffer it is taken from (members of the same object).
ArrayView<uint32_t> dwords_of(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), static_cast<uint32_t>(buffer.size() / 4));
}

constexpr Engine kEngines[] = {Engine::Rcs0, Engine::Bcs0, Engine::Vcs0, Engine::Vcs1, Engine::Vecs0};

constexpr uint32_t index_of(Engine engine) { return static_cast<uint32_t>(engine); }

MemStatus from_forcewake(intel_mem::ForcewakeStatus status) {
  switch (status) {
    case intel_mem::ForcewakeStatus::Ok: return MemStatus::Ok;
    case intel_mem::ForcewakeStatus::Timeout: return MemStatus::NoWake;
    case intel_mem::ForcewakeStatus::Dead: return MemStatus::Dead;
    case intel_mem::ForcewakeStatus::NoDomain: return MemStatus::Invalid;
  }
  return MemStatus::Invalid;
}

}  // namespace

const char* skl_gt_step_name(SklGtStep step) {
  switch (step) {
    case SklGtStep::None: return "none";
    case SklGtStep::Sanitize: return "forcewake";
    case SklGtStep::Reset: return "GT reset";
    case SklGtStep::Topology: return "fuses";
    case SklGtStep::Clocks: return "timestamp clock";
    case SklGtStep::Memory: return "GGTT and stolen memory";
    case SklGtStep::Vgpu: return "GVT-g ranges";
    case SklGtStep::Buffers: return "buffers";
    case SklGtStep::BringUp: return "GT bring-up";
    case SklGtStep::Rc6: return "RC6";
    case SklGtStep::Interrupts: return "interrupts";
    case SklGtStep::Rps: return "RPS";
    case SklGtStep::KernelContexts: return "kernel contexts";
    case SklGtStep::Running: return "running";
  }
  return "?";
}

IntelSklGt::IntelSklGt(const IntelSklGtResources& resources, const IntelSklGtOptions& options)
    : identity_(resources.identity), device_(resources.identity.mem_device()), resources_(resources), options_(options) {}

bool IntelSklGt::kernel_context(Engine e, KernelContextView* out) const {
  const KernelContext* kc = contexts_[index_of(e)].get();
  if (!kc || !out) return false;
  out->image = dwords_of(kc->image.memory);
  out->ring = dwords_of(kc->ring.memory);
  out->image_ggtt = kc->image.ggtt;
  out->ring_ggtt = kc->ring.ggtt;
  out->tail = kc->tail;
  return true;
}

MemStatus IntelSklGt::fail(SklGtStep step, MemStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  teardown();
  return status;
}

// ---------------------------------------------------------------- buffers

MemStatus IntelSklGt::allocate(GpuBuffer& buffer, uint64_t bytes, CacheLevel cache) {
  if (!buffer.memory.allocate(*resources_.allocator, bytes, kPage)) [[unlikely]] return MemStatus::OutOfMemory;
  // Section 4 step 1: the GPU addresses 39 bits.
  if (!dma_reachable(buffer.memory.bus(), buffer.memory.size())) [[unlikely]] {
    buffer.memory.release();
    return MemStatus::OutOfMemory;
  }
  intel_mem::GgttPlacement placement;
  placement.cache = cache;
  MemStatus st = ggtt_->allocate(buffer.memory.size(), placement, &buffer.ggtt);
  if (st != MemStatus::Ok) [[unlikely]] {
    buffer.memory.release();
    return st;
  }
  st = ggtt_->bind_contiguous(buffer.ggtt, buffer.memory.bus(), buffer.memory.size(), cache);
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_->release(buffer.ggtt);   // the range was never bound: nothing to point back at scratch
    buffer.memory.release();
    return st;
  }
  buffer.bound = true;
  buffer.epoch = __atomic_load_n(&epoch_, __ATOMIC_ACQUIRE);
  return MemStatus::Ok;
}

// The entries go back to scratch before the memory is freed, so a GPU access after this cannot reach memory that is reused.
// A buffer of an earlier run (a client's, released after stop()) has no entries in today's GGTT: only its memory goes.
void IntelSklGt::release(GpuBuffer& buffer) {
  if (buffer.bound && ggtt_ && buffer.epoch == __atomic_load_n(&epoch_, __ATOMIC_ACQUIRE)) {
    (void)ggtt_->unbind(buffer.ggtt, buffer.memory.size());   // best effort: the device may be gone
    (void)ggtt_->release(buffer.ggtt);
  }
  buffer.bound = false;
  buffer.ggtt = 0;
  buffer.memory.release();
}

// ---------------------------------------------------------------- start

MemStatus IntelSklGt::prepare() {
  allocators::IAllocator& a = *resources_.allocator;
  policy_ = resources_.vgpu ? vgpu_policy(resources_.vgpu_info) : native_policy();
  intel_mem::IntelMemForcewake::Config fw;
  fw.device = device_;
  driver::IRegisterSpace* well_space = resources_.bar0;
  if (!policy_.forcewake) {
    // 15.8 rule 5: the host handles the wells. The shared forcewake code runs as usual over a space that answers the handshake itself;
    // the request/acknowledge pairs come from the same code (a probe object that touches no register).
    const intel_mem::IntelMemForcewake probe(*resources_.bar0, *resources_.time, fw);
    IntelSklVgpuWells::Well wells[IntelSklVgpuWells::kMaxWells];
    uint32_t n = 0;
    for (uint32_t d = 0; d < intel_mem::kDomainCount && n < IntelSklVgpuWells::kMaxWells; ++d) {
      intel_mem::ForcewakeRegisters r;
      if (probe.registers_of(static_cast<intel_mem::Domain>(d), &r)) wells[n++] = IntelSklVgpuWells::Well{r.request, r.ack};
    }
    wells_ = UniquePointer<IntelSklVgpuWells>::make(a, *resources_.bar0, ArrayView<const IntelSklVgpuWells::Well>(wells).first(n));
    if (!wells_) [[unlikely]] return MemStatus::OutOfMemory;
    well_space = wells_.get();
  }
  forcewake_ = UniquePointer<intel_mem::IntelMemForcewake>::make(a, *well_space, *resources_.time, fw);
  if (!forcewake_) [[unlikely]] return MemStatus::OutOfMemory;
  uncore_ = UniquePointer<intel_mem::IntelMemUncore>::make(a, *resources_.bar0, *resources_.time, *forcewake_, device_);
  pcode_ = UniquePointer<intel_mem::IntelMemPcode>::make(a, *resources_.bar0, *resources_.time, device_);
  split_ = UniquePointer<IntelSklBar0>::make(a, *resources_.bar0);
  if (!uncore_ || !pcode_ || !split_) [[unlikely]] return MemStatus::OutOfMemory;
  tlb_ = UniquePointer<intel_mem::IntelMemTlb>::make(a, *uncore_);
  if (!tlb_) [[unlikely]] return MemStatus::OutOfMemory;
  driver::IRegisterSpace* gtt = &split_->gtt();
  if (resources_.vgpu) {
    vgpu_gtt_ = UniquePointer<IntelSklVgpuGtt>::make(a, split_->gtt(), resources_.vgpu_info);
    channel_ = UniquePointer<IntelSklVgpuChannel>::make(a, *resources_.bar0);
    if (!vgpu_gtt_ || !channel_) [[unlikely]] return MemStatus::OutOfMemory;
    gtt = vgpu_gtt_.get();
  }
  ggtt_ = UniquePointer<intel_mem::IntelMemGgtt>::make(a, *gtt, *uncore_, *tlb_, a);
  golden_ = UniquePointer<intel_mem::IntelMemGoldenContext>::make(a, a);
  if (!ggtt_ || !golden_) [[unlikely]] return MemStatus::OutOfMemory;
  return MemStatus::Ok;
}

// Steps 2 to 4, every well held.
MemStatus IntelSklGt::early_steps(SklGtStep* step) {
  intel_mem::IntelMemWellHold hold(*forcewake_);
  *step = SklGtStep::Sanitize;
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  // Step 2: the GT's state is unknown (the firmware may have run its engines). The engines the family can have are stopped first.
  MemStatus st = MemStatus::Ok;
  if (options_.reset_at_start) {
    *step = SklGtStep::Reset;
    IntelSklReset reset(*uncore_, features_of(identity_).engines);
    st = reset.reset_gt();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // Step 3.
  *step = SklGtStep::Topology;
  st = read_topology(*uncore_, identity_, &topology_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *step = SklGtStep::Clocks;
  st = read_timestamp_clock(*uncore_, identity_, &timestamp_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!timestamp_.clock.valid()) [[unlikely]] return MemStatus::Invalid;
  // Step 4: sizes from the configuration space.
  *step = SklGtStep::Memory;
  return read_memory_layout(identity_, *uncore_, *resources_.config, &layout_);
}

MemStatus IntelSklGt::start(driver::IInterruptLines* lines, IIntelSklMessageTarget* target) {
  kernel::ScopedMutex lock(lifecycle_);
  if (state_ != State::Stopped) [[unlikely]] return MemStatus::Busy;
  failed_step_ = SklGtStep::None;
  mem_step_ = intel_mem::GtStep::None;
  failed_status_ = MemStatus::Ok;
  if (!resources_.bar0 || !resources_.time || !resources_.allocator || !resources_.config) [[unlikely]] return MemStatus::BadArgument;
  if (!IntelSklBar0::splittable(*resources_.bar0) || !identity_.mem_device().valid()) [[unlikely]] return MemStatus::BadArgument;
  lines_ = lines;
  target_ = target;
  MemStatus st = prepare();
  if (st != MemStatus::Ok) [[unlikely]] return fail(SklGtStep::Buffers, st);

  allocators::IAllocator& a = *resources_.allocator;
  // Step 1: firmware's forcewake requests cleared.
  st = from_forcewake(forcewake_->reset());
  if (st != MemStatus::Ok) [[unlikely]] return fail(SklGtStep::Sanitize, st);
  if (!uncore_->start()) [[unlikely]] return fail(SklGtStep::Sanitize, MemStatus::Dead);
  SklGtStep step = SklGtStep::None;
  st = early_steps(&step);   // steps 2 to 4 with every well held (released before teardown can run)
  if (st != MemStatus::Ok) [[unlikely]] return fail(step, st);
  if (!scratch_.memory.allocate(a, kPage, kPage)) [[unlikely]] return fail(SklGtStep::Buffers, MemStatus::OutOfMemory);
  if (!dma_reachable(scratch_.memory.bus(), kPage)) [[unlikely]] return fail(SklGtStep::Buffers, MemStatus::OutOfMemory);
  scratch_.memory.clean();
  IntelSklGgttOptions options;
  options.scratch_bus = scratch_.memory.bus();
  options.aperture_bytes = resources_.aperture_bytes;
  // A guest's planes are the host's virtual display: there is no firmware framebuffer of its own to keep.
  options.framebuffer_start = resources_.vgpu ? 0 : resources_.framebuffer_start;
  options.framebuffer_bytes = resources_.vgpu ? 0 : resources_.framebuffer_bytes;
  // 8: with the GuC, nothing it reads is placed below the WOPCM or at or above 0xFEE00000.
  options.guc = uc_wanted();
  options.guc_wopcm_bytes = options.guc ? skl_guc_ggtt_floor(identity_) : 0;
  // IntelMemGgtt keeps the first two pages for itself (error capture) and refuses a preserved range over them, but the firmware's
  // framebuffer usually starts at GGTT 0. Keep what lies above them; the first 8 KiB of the image (its top rows) then scan scratch
  // until the display driver takes the plane over (status file: integration request to IntelMemGgtt).
  constexpr uint64_t kGgttLowReserve = 2 * kPage;
  if (options.framebuffer_bytes != 0 && options.framebuffer_start < kGgttLowReserve) {
    const uint64_t cut = kGgttLowReserve - options.framebuffer_start;
    options.framebuffer_bytes = options.framebuffer_bytes > cut ? options.framebuffer_bytes - cut : 0;
    options.framebuffer_start = options.framebuffer_bytes != 0 ? kGgttLowReserve : 0;
  }
  st = ggtt_config(identity_, layout_, options, &ggtt_config_);
  if (st != MemStatus::Ok) [[unlikely]] return fail(SklGtStep::Memory, st);
  if (resources_.vgpu) {
    // 15.8 rule 3, against the GGTT the configuration word describes (capped at 4 GiB as IntelMemGgtt caps it).
    const uint64_t entries = ggtt_config_.entries;
    const uint64_t cap = (uint64_t{4} << 30) / kPage;
    const uint64_t ggtt_bytes = (entries < cap ? entries : cap) * kPage;
    if (check_vgpu_ranges(resources_.vgpu_info, resources_.aperture_bytes, ggtt_bytes) != VgpuRefusal::None) [[unlikely]] {
      return fail(SklGtStep::Vgpu, MemStatus::Invalid);
    }
    balloon_count_ = balloon_spans(resources_.vgpu_info, resources_.aperture_bytes, ggtt_bytes, ArrayView<VgpuSpan>(balloon_));
  }

  // The lists and parts that need the topology.
  gt_list_ = IntelSklWaList{};
  clock_gating_workarounds(identity_, gt_list_);
  gt_workarounds(identity_, topology_, gt_list_);
  if (!gt_list_.ok()) [[unlikely]] return fail(SklGtStep::BringUp, MemStatus::Invalid);
  reset_ = UniquePointer<IntelSklReset>::make(a, *uncore_, topology_.engines);
  interrupts_ = UniquePointer<IntelSklInterrupts>::make(a, *uncore_, topology_.engines);
  IntelSklRc6Config rc6;
  rc6.engines = topology_.engines;
  rc6.reserved_base = layout_.reserved_base;
  rc6.reserved_size = layout_.reserved_bytes;
  rc6_ = UniquePointer<IntelSklRc6>::make(a, *uncore_, identity_, rc6);
  if (!reset_ || !interrupts_ || !rc6_) [[unlikely]] return fail(SklGtStep::Buffers, MemStatus::OutOfMemory);
  rps_ = UniquePointer<IntelSklRps>::make(a, *uncore_, identity_.big_core() ? pcode_.get() : nullptr, interrupts_.get(), identity_,
                                          timestamp_.clock);
  if (!rps_) [[unlikely]] return fail(SklGtStep::Buffers, MemStatus::OutOfMemory);

  // Steps 5 to 10 through the shared order. RC6, RPS and the interrupts are this unit's (status file: R1 and the RPS/RC6 rows).
  intel_mem::IntelMemGtParts parts;
  parts.uncore = uncore_.get();
  parts.ggtt = ggtt_.get();
  gt_ = UniquePointer<intel_mem::IntelMemGt>::make(a, device_, parts, static_cast<intel_mem::IIntelMemGtHooks&>(*this));
  if (!gt_) [[unlikely]] return fail(SklGtStep::Buffers, MemStatus::OutOfMemory);
  intel_mem::IntelMemGtConfig config;
  config.stolen.device = resources_.config;
  config.stolen.aperture_bytes = resources_.aperture_bytes;
  config.ggtt = ggtt_config_;
  config.engines = engine_set_of(topology_.engines);
  config.uses_64k_pages = policy_.pages_64k;   // IntelSklAddressSpace maps 64 KiB pages (9.2) unless a vGPU forbids them
  st = gt_->initialize(config);
  if (st != MemStatus::Ok) [[unlikely]] {
    mem_step_ = gt_->failed_step();
    // An allocation of the hooks reports itself as its GT step; say Buffers where memory ran out, Vgpu where the ballooning failed.
    if (balloon_failed_) [[unlikely]] return fail(SklGtStep::Vgpu, st);
    return fail(st == MemStatus::OutOfMemory ? SklGtStep::Buffers : SklGtStep::BringUp, st);
  }
  st = power_up();
  if (st != MemStatus::Ok) [[unlikely]] return st;   // power_up() failed through fail()
  state_ = State::Running;
  failed_step_ = SklGtStep::None;
  open_lanes();
  start_uc();
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- GuC and HuC (8)

// After 7.1 (the golden render image exists). The GT runs whatever the GuC does.
void IntelSklGt::start_uc() {
  if (!uc_wanted()) return;
  allocators::IAllocator& a = *resources_.allocator;
  uc_ggtt_ = UniquePointer<IntelSklUcGgtt>::make(a, *ggtt_, a);
  uc_forcewake_ = UniquePointer<IntelSklUcForcewake>::make(a, *forcewake_);
  if (!uc_ggtt_ || !uc_forcewake_) [[unlikely]] {
    uc_ggtt_.reset();
    uc_forcewake_.reset();
    return;   // (uc_state() Off: the GT runs without the GuC)
  }
  IntelSklUcResources r;
  r.mmio = resources_.bar0;
  r.time = resources_.time;
  r.allocator = &a;
  r.ggtt = uc_ggtt_.get();
  r.forcewake = uc_forcewake_.get();
  r.firmware = resources_.firmware;
  uc_ = UniquePointer<IntelSklUc>::make(a, r, static_cast<IIntelSklUcHost&>(*this), identity_, topology_, options_.uc);
  if (!uc_) [[unlikely]] return;
  uc_running(uc_->start());
}

// The GuC came up (or did not): its interrupt in bank 2 and the worker while it runs.
void IntelSklGt::uc_running(SklUcState state) {
  if (state != SklUcState::Running) {
    if (interrupts_ && interrupts_->installed()) (void)interrupts_->set_guc_events(0);
    return;
  }
  if (interrupts_ && interrupts_->installed()) (void)interrupts_->set_guc_events(guc::kInterruptVector);   // (NotReady: polled instead)
  if (!uc_work_.threaded()) (void)uc_work_.start("intel-skl guc", &IntelSklGt::uc_worker, this);   // (false: service() runs it)
}

void IntelSklGt::uc_worker(void* context) { static_cast<IntelSklGt*>(context)->run_uc_worker(); }

void IntelSklGt::run_uc_worker() {
  kernel::ScopedMutex lock(lifecycle_);
  if (state_ != State::Running || !uc_) return;
  if (__atomic_exchange_n(&uc_reset_pending_, 0u, __ATOMIC_ACQ_REL) != 0) {
    __atomic_add_fetch(&uc_resets_, 1u, __ATOMIC_ACQ_REL);
    (void)reset_gt_locked();   // a failure stops the GT (failed_step() says where)
    if (state_ != State::Running || !uc_) return;
  }
  uc_->service();
}

void IntelSklGt::service() {
  if (!uc_work_.threaded()) (void)uc_work_.pump();
}

void IntelSklGt::uc_reset_wanted() {
  __atomic_store_n(&uc_reset_pending_, 1u, __ATOMIC_RELEASE);
  uc_work_.signal();
}

void IntelSklGt::uc_work_wanted() { uc_work_.signal(); }

void IntelSklGt::on_guc_events(uint16_t vector) {
  if (uc_) uc_->interrupt(vector);
}

int32_t IntelSklGt::huc_status() const {
  if (!uc_) return -intel_mem::err::kOpNotSupp;
  return uc_->huc_user_status();
}

// 7.1 step 6.5 of GuCHuC.md: the render class's image is the golden render context (its status page zero, then the state the golden run
// left); the other classes' are their kernel context images as built.
bool IntelSklGt::uc_default_image(Engine engine, ByteView out) const {
  if (out.size() != skl_golden_image_bytes(identity_, engine)) [[unlikely]] return false;
  if (engine == Engine::Rcs0) {
    if (!golden_ || !golden_->valid()) [[unlikely]] return false;
    const ConstByteView state = golden_->bytes();
    ByteView page, rest;
    if (!out.try_subview(0, kPage, &page) || !out.try_subview(kPage, out.size() - kPage, &rest)) [[unlikely]] return false;
    // The copy holds every page after the status page of the image as laid out (with any guard page): the GuC takes the image's length.
    const size_t used = state.size() < rest.size() ? state.size() : rest.size();
    ByteView head, tail;
    ConstByteView from;
    if (!rest.try_subview(0, used, &head) || !rest.try_subview(used, rest.size() - used, &tail) || !state.try_subview(0, used, &from))
        [[unlikely]] {
      return false;
    }
    page.fill(0);
    tail.fill(0);
    return head.copy_from(from);
  }
  const KernelContext* kc = contexts_[index_of(engine)].get();
  if (!kc) [[unlikely]] return false;
  const ConstByteView image = kc->image.memory.view();
  ConstByteView used;
  if (!image.try_subview(0, out.size(), &used)) [[unlikely]] return false;
  return out.copy_from(used);
}

// Steps 11 and 12 (and after resume and reset). On failure everything is torn down.
MemStatus IntelSklGt::power_up() {
  SklGtStep step = SklGtStep::None;
  const MemStatus st = power_up_held(&step);
  if (st != MemStatus::Ok) [[unlikely]] return fail(step, st);
  return MemStatus::Ok;
}

MemStatus IntelSklGt::power_up_held(SklGtStep* step) {
  intel_mem::IntelMemWellHold hold(*forcewake_);
  *step = SklGtStep::Rc6;
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  rc6_on_ = false;
  rps_on_ = false;
  MemStatus st = MemStatus::Ok;
  if (policy_.rc6) {   // 15.8 rule 5: never as a guest
    st = rc6_->enable();
    // NotReady: an LP part whose firmware did not set RC6 up (15.2): the GT runs without it.
    if (st == MemStatus::Ok) rc6_on_ = true;
    else if (st != MemStatus::NotReady) [[unlikely]] return st;
  }
  *step = SklGtStep::Interrupts;
  st = interrupts_->install(lines_, target_, this);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *step = SklGtStep::Rps;
  st = rps_->read_limits();
  if (st == MemStatus::Ok) st = rps_->enable();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  rps_on_ = true;
  if (identity_.big_core()) return rps_->ring_frequencies();
  return MemStatus::Ok;
}

void IntelSklGt::power_down() {
  if (interrupts_) interrupts_->uninstall();
  if (rps_ && rps_on_) (void)rps_->disable();   // best effort: the device may be why we are here
  if (rc6_ && rc6_on_) (void)rc6_->disable();
  rps_on_ = false;
  rc6_on_ = false;
}

void IntelSklGt::teardown() {
  close_lanes(true);
  // The GuC is unloaded while the GGTT and its interrupt are still there; it goes after the thread half has stopped (power_down), since
  // the thread half hands it the GuC's events.
  if (uc_) uc_->stop();
  power_down();
  uc_.reset();
  uc_ggtt_.reset();
  uc_forcewake_.reset();
  __atomic_store_n(&uc_reset_pending_, 0u, __ATOMIC_RELEASE);
  if (gt_ && gt_->running()) (void)gt_->stop();
  for (UniquePointer<KernelContext>& kc : contexts_) {
    if (!kc) continue;
    release(kc->ring);
    release(kc->image);
    kc.reset();
  }
  release(golden_batch_);
  release(indirect_);
  if (ppgtt_announced_ && channel_ && vm_) (void)channel_->notify_ppgtt4(false, vm_->pml4());   // code 5 before the tables go
  ppgtt_announced_ = false;
  vm_.reset();
  for (uint32_t i = 0; i < kEngineCount; ++i) {
    engines_[i].reset();
    release(status_pages_[i]);
  }
  gt_.reset();
  rps_.reset();
  rc6_.reset();
  interrupts_.reset();
  reset_.reset();
  golden_.reset();
  ggtt_.reset();
  tlb_.reset();
  split_.reset();
  pcode_.reset();
  uncore_.reset();
  forcewake_.reset();
  channel_.reset();
  vgpu_gtt_.reset();
  wells_.reset();
  balloon_count_ = 0;
  balloon_failed_ = false;
  scratch_.memory.release();
  indirect_bytes_ = 0;
  state_ = State::Stopped;
  __atomic_fetch_add(&epoch_, 1u, __ATOMIC_ACQ_REL);   // every GGTT range of this run is gone
}

void IntelSklGt::stop() {
  uc_work_.stop();   // (before the lock: the worker takes it)
  kernel::ScopedMutex lock(lifecycle_);
  if (!forcewake_) {
    state_ = State::Stopped;
    return;
  }
  teardown();
}

// ---------------------------------------------------------------- hooks

// Section 8: execlist rendering needs no firmware. The GuC, when wanted, is loaded after the GT runs (start_uc), because its ADS takes the
// golden render image of step 10.
MemStatus IntelSklGt::load_firmware(bool resume) {
  (void)resume;
  return MemStatus::Ok;
}

// Steps 6 to 8: clock gating, the GT workarounds and the MOCS tables, by MMIO.
MemStatus IntelSklGt::program_gt() {
  MemStatus st = intel_skl::apply_workarounds(*uncore_, gt_list_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return program_mocs(*uncore_, identity_, topology_.engines);
}

MemStatus IntelSklGt::start_engine_objects() {
  for (Engine e : kEngines) {
    if ((topology_.engines & engine_bit(e)) == 0) continue;
    const MemStatus st = engines_[index_of(e)]->start();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

// Steps 6 to 9.
MemStatus IntelSklGt::start_engines(bool resume) {
  MemStatus st = program_gt();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!resume && !engines_[index_of(Engine::Rcs0)]) {
    // 15.8 rule 3: the GGTT outside the vGPU's ranges is reserved before the first object is placed.
    if (resources_.vgpu) {
      st = balloon_ggtt(*ggtt_, balloon());
      if (st != MemStatus::Ok) [[unlikely]] {
        balloon_failed_ = true;
        return st;
      }
    }
    for (Engine e : kEngines) {
      if ((topology_.engines & engine_bit(e)) == 0) continue;
      GpuBuffer& page = status_pages_[index_of(e)];
      st = allocate(page, kPage, CacheLevel::Cached);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      engines_[index_of(e)] =
          UniquePointer<IntelSklEngine>::make(*resources_.allocator, *uncore_, identity_, e, dwords_of(page.memory), page.ggtt);
      if (!engines_[index_of(e)]) [[unlikely]] return MemStatus::OutOfMemory;
    }
  }
  return start_engine_objects();
}

// 6.2: what was programmed by MMIO, read back.
MemStatus IntelSklGt::apply_workarounds(bool resume) {
  (void)resume;
  MemStatus st = verify_workarounds(*uncore_, gt_list_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = verify_pat(*uncore_, identity_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return verify_walker_workarounds(*uncore_, identity_, policy_.pages_64k, false);
}

MemStatus IntelSklGt::create_kernel_context(Engine engine) {
  UniquePointer<KernelContext>& slot = contexts_[index_of(engine)];
  slot = UniquePointer<KernelContext>::make(*resources_.allocator, device_);
  if (!slot) [[unlikely]] return MemStatus::OutOfMemory;
  KernelContext& kc = *slot;
  MemStatus st = allocate(kc.image, uint64_t{context_pages(identity_, engine)} * kPage, CacheLevel::Cached);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = allocate(kc.ring, kKernelRingBytes, CacheLevel::Cached);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  IntelSklContextConfig config;
  config.engine = engine;
  config.image_ggtt = kc.image.ggtt;
  config.ring_ggtt = kc.ring.ggtt;
  config.ring_size = kKernelRingBytes;
  config.pml4 = vm_->pml4();
  if (engine == Engine::Rcs0) {
    config.indirect_batch_ggtt = indirect_.ggtt;
    config.indirect_batch_bytes = indirect_bytes_;
  }
  intel_mem::ContextSetup setup;
  st = gen9_context_setup(identity_, topology_, config, &setup);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = kc.context.create(setup, dwords_of(kc.image.memory));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  kc.software_id = index_of(engine) + 1;   // unique per engine; the tag of its events
  kc.tail = 0;
  return MemStatus::Ok;
}

// Submits an engine's kernel context and waits until it is switched out completed (the interrupts are not installed while this runs, so
// this is the only reader of the status buffer).
MemStatus IntelSklGt::run_kernel_context(Engine engine, bool force_restore) {
  KernelContext* kc = contexts_[index_of(engine)].get();
  IntelSklEngine* e = engines_[index_of(engine)].get();
  if (!kc || !e) [[unlikely]] return MemStatus::NotReady;
  bool force = false;
  MemStatus st = kc->context.set_tail(kc->tail, &force);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  kc->ring.memory.clean();
  kc->image.memory.clean();
  Gen9DescriptorConfig dc;
  dc.image_ggtt = kc->image.ggtt;
  dc.software_id = kc->software_id;
  dc.force_restore = force || force_restore;
  uint64_t descriptor = 0;
  st = gen9_descriptor(identity_, dc, &descriptor);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const intel_mem::ExeclistElement element[1] = {{descriptor, kc->software_id}};
  st = e->execlists().submit(ArrayView<const intel_mem::ExeclistElement>(element));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  driver::ITimeSource& time = *resources_.time;
  const uint64_t deadline = time.now_us() + options_.context_timeout_us;
  for (;;) {
    intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
    uint32_t count = 0;
    st = e->execlists().process_csb(ArrayView<intel_mem::ExeclistEvent>(events), &count);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    bool done = false;
    for (uint32_t i = 0; i < count; ++i) {
      done |= events[i].kind == intel_mem::ExeclistEventKind::SwitchedOut && events[i].tag == kc->software_id && events[i].completed;
    }
    if (done) {
      __atomic_fetch_add(&completions_[index_of(engine)], 1, __ATOMIC_ACQ_REL);
      kc->image.memory.invalidate();
      return MemStatus::Ok;
    }
    if (time.now_us() >= deadline) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(options_.poll_interval_us);
  }
}

// Step 10.
MemStatus IntelSklGt::create_golden_contexts() {
  allocators::IAllocator& a = *resources_.allocator;
  vm_ = UniquePointer<IntelSklAddressSpace>::make(a, identity_, a, policy_.pages_64k);
  if (!vm_) [[unlikely]] return MemStatus::OutOfMemory;
  MemStatus st = vm_->initialize();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (channel_) {
    // 15.8: the host shadows the page tables when it is told of them (code 4, the PML4 in PDP0).
    st = channel_->notify_ppgtt4(true, vm_->pml4());
    if (st != MemStatus::Ok) [[unlikely]] return st;
    ppgtt_announced_ = true;
  }
  const intel_mem::IntelMemCommands commands(device_);

  // 10.4: the render engine's indirect-context batch; L3SQCREG4 is saved to the page's last dword (beyond the 63 lines a batch may take).
  st = allocate(indirect_, kPage, CacheLevel::Cached);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  IndirectBatchConfig indirect;
  indirect.l3sqcreg4_scratch = indirect_.ggtt + kPage - 4;
  indirect.pooled_eu = topology_.pooled_eu;
  st = build_indirect_batch(commands, dwords_of(indirect_.memory).first(kPage / 4 - 16), indirect, &indirect_bytes_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  indirect_.memory.clean();

  for (Engine e : kEngines) {
    if ((topology_.engines & engine_bit(e)) == 0) continue;
    st = create_kernel_context(e);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }

  // 7.4: the golden batch, in the GGTT and at the same address in the kernel address space (its state bases point into it).
  GoldenBatchLayout layout;
  uint64_t bytes = 2 * kPage;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    release(golden_batch_);
    st = allocate(golden_batch_, bytes, CacheLevel::Cached);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = build_golden_batch(commands, dwords_of(golden_batch_.memory), golden_batch_.ggtt, topology_.pooled_eu, &layout);
    if (st != MemStatus::NoSpace || layout.total_bytes <= bytes) break;
    bytes = (uint64_t{layout.total_bytes} + kPage - 1) & ~uint64_t{kPage - 1};
  }
  if (st != MemStatus::Ok) [[unlikely]] return st;
  golden_batch_.memory.clean();
  st = vm_->map(golden_batch_.ggtt, golden_batch_.memory.bus(), golden_batch_.memory.size(), ObjectKind::Default);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // The render kernel context's ring: the context workaround list (16.2), the golden batch, padding to a qword tail.
  KernelContext& render = *contexts_[index_of(Engine::Rcs0)];
  IntelSklWaList context_list;
  context_workarounds(identity_, topology_, context_list);
  intel_mem::IntelMemCommandWriter w(dwords_of(render.ring.memory));
  st = emit_context_workarounds(commands, w, context_list);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = emit_golden_start(commands, w, golden_batch_.ggtt, layout);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!w.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  render.tail = static_cast<uint32_t>(w.count() * 4);
  st = run_kernel_context(Engine::Rcs0, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return golden_->capture(render.context);
}

// Undo of steps 9 and 10 (also before suspend): every engine's streamer stopped (STOP_RING, MODE_IDLE awaited with the timeouts of 15.6
// step 1). An engine that does not idle is left stopping; nothing more is submitted to it.
void IntelSklGt::stop_engines() {
  if (!uncore_) return;
  for (Engine e : kEngines) {
    if (!engines_[index_of(e)]) continue;
    const uint32_t mi_mode = engine_info(e).base + kMiMode;
    if (!uncore_->write32(mi_mode, reset::kMiModeStop)) [[unlikely]] continue;
    bool dead = false;
    auto idle = [&] {
      uint32_t mode = 0;
      if (!uncore_->read32(mi_mode, &mode)) return false;
      dead = mode == 0xFFFFFFFFu;
      return dead || (mode & reset::kModeIdle) != 0;
    };
    (void)driver::IRegisterSpace::poll(*resources_.time, reset::kStopTimeoutUs, reset::kStopPollUs, idle);
  }
}

// ---------------------------------------------------------------- interrupt listener (thread half)

void IntelSklGt::on_engine_events(Engine engine, uint16_t events) {
  if ((events & intel_mem::kEventContextSwitch) == 0) return;
  IntelSklEngine* e = engines_[index_of(engine)].get();
  if (!e) [[unlikely]] return;
  intel_mem::ExeclistEvent list[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  uint32_t count = 0;
  if (e->execlists().process_csb(ArrayView<intel_mem::ExeclistEvent>(list), &count) != MemStatus::Ok) [[unlikely]] return;
  uint64_t done = 0;
  for (uint32_t i = 0; i < count; ++i) done += list[i].kind == intel_mem::ExeclistEventKind::SwitchedOut && list[i].completed;
  if (done) __atomic_fetch_add(&completions_[index_of(engine)], done, __ATOMIC_ACQ_REL);
}

// 14 and 15.6: an instruction error means the running context hung; the engine is reset and started again. When that fails the engine
// is marked lost (the device instance escalates to reset_gt()).
void IntelSklGt::on_engine_error(Engine engine, uint32_t eir, bool hang) {
  (void)eir;
  if (!hang) return;
  IntelSklEngine* e = engines_[index_of(engine)].get();
  if (!e || !reset_) [[unlikely]] return;
  // The guilty request and whatever followed it on this engine are lost: client waiters see the new generation.
  __atomic_fetch_add(&lanes_[index_of(engine)].generation, 1u, __ATOMIC_ACQ_REL);
  MemStatus st = reset_->reset_engine(engine);
  if (st == MemStatus::Ok) st = reset_->restart_engine(*e);
  if (st != MemStatus::Ok) [[unlikely]] {
    __atomic_fetch_or(&lost_engines_, uint32_t{engine_bit(engine)}, __ATOMIC_ACQ_REL);
    return;
  }
  __atomic_fetch_add(&engine_resets_, 1u, __ATOMIC_ACQ_REL);
}

void IntelSklGt::on_pm_events(uint16_t events) {
  if (!rps_ || !rps_on_) return;
  // A failed frequency write leaves the previous request in place; the next event tries again.
  (void)rps_->on_events(events);
}

void IntelSklGt::poll() {
  if (interrupts_ && interrupts_->installed()) interrupts_->poll();
  if (uc_) uc_->poll(interrupts_delivered());
}

// ---------------------------------------------------------------- suspend, resume, reset

// Waits until nothing is on an engine any more (its status buffer says the last context switched out), up to the context timeout.
void IntelSklGt::drain_engine(Engine engine) {
  IntelSklEngine* e = engines_[index_of(engine)].get();
  if (!e) return;
  driver::ITimeSource& time = *resources_.time;
  const uint64_t deadline = time.now_us() + options_.context_timeout_us;
  while (e->execlists().pending()) {
    intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
    uint32_t count = 0;
    if (e->execlists().process_csb(ArrayView<intel_mem::ExeclistEvent>(events), &count) != MemStatus::Ok) [[unlikely]] return;
    if (!e->execlists().pending() || time.now_us() >= deadline) return;
    time.delay_us(options_.poll_interval_us);
  }
}

void IntelSklGt::close_lanes(bool reset) {
  for (Lane& lane : lanes_) {
    kernel::ScopedMutex hold(lane.lock);   // a client submission in progress finishes its ELSP write first
    __atomic_store_n(&accepting_, 0u, __ATOMIC_RELEASE);
    if (reset) __atomic_fetch_add(&lane.generation, 1u, __ATOMIC_ACQ_REL);
  }
}

void IntelSklGt::open_lanes() { __atomic_store_n(&accepting_, 1u, __ATOMIC_RELEASE); }

void IntelSklGt::drain_csb(Engine engine) {
  IntelSklEngine* e = engines_[index_of(engine)].get();
  if (!e) [[unlikely]] return;
  intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  uint32_t count = 0;
  if (e->execlists().process_csb(ArrayView<intel_mem::ExeclistEvent>(events), &count) != MemStatus::Ok) [[unlikely]] return;
  uint64_t done = 0;
  for (uint32_t i = 0; i < count; ++i) done += events[i].kind == intel_mem::ExeclistEventKind::SwitchedOut && events[i].completed;
  if (done) __atomic_fetch_add(&completions_[index_of(engine)], done, __ATOMIC_ACQ_REL);
}

MemStatus IntelSklGt::suspend() {
  uc_work_.stop();   // (before the lock: the worker takes it)
  kernel::ScopedMutex lock(lifecycle_);
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  close_lanes(false);   // no client request starts from here on; those in flight are drained below
  // GuCHuC.md 15.3: the GuC soft-reset while CT still works; it does not interrupt from here on.
  if (uc_) {
    if (interrupts_) (void)interrupts_->set_guc_events(0);
    uc_->suspend();
  }
  // The thread half stops first: from here on this is the only user of the status buffers.
  if (interrupts_) interrupts_->uninstall();
  for (Engine e : kEngines) drain_engine(e);
  power_down();
  const MemStatus st = gt_->suspend();
  state_ = State::Suspended;
  return st;
}

// 7.5: the ring registers come back by loading a context on each engine, the render engine's first.
MemStatus IntelSklGt::load_kernel_contexts() {
  intel_mem::IntelMemWellHold hold(*forcewake_);
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  for (Engine e : kEngines) {
    if (!contexts_[index_of(e)]) continue;
    const MemStatus st = run_kernel_context(e, true);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

MemStatus IntelSklGt::resume() {
  kernel::ScopedMutex lock(lifecycle_);
  if (state_ != State::Suspended) [[unlikely]] return MemStatus::NotReady;
  failed_step_ = SklGtStep::None;
  MemStatus st = gt_->resume();
  if (st != MemStatus::Ok) [[unlikely]] {
    mem_step_ = gt_->failed_step();
    return fail(SklGtStep::BringUp, st);
  }
  st = load_kernel_contexts();
  if (st != MemStatus::Ok) [[unlikely]] return fail(SklGtStep::KernelContexts, st);
  st = power_up();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  state_ = State::Running;
  open_lanes();
  if (uc_) uc_running(uc_->resume());
  return MemStatus::Ok;
}

// 15.6, then 7.5 "after a GT reset": steps 5 to 9 (the GGTT survives), every well held.
MemStatus IntelSklGt::reprogram_after_reset(SklGtStep* step) {
  intel_mem::IntelMemWellHold hold(*forcewake_);
  *step = SklGtStep::Reset;
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus st = reset_->reset_gt();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *step = SklGtStep::BringUp;
  st = program_pat(*uncore_, identity_);
  if (st == MemStatus::Ok) st = apply_walker_workarounds(*uncore_, identity_, policy_.pages_64k, false);
  if (st == MemStatus::Ok) st = start_engines(true);
  if (st == MemStatus::Ok) st = apply_workarounds(true);
  return st;
}

MemStatus IntelSklGt::reset_gt() {
  kernel::ScopedMutex lock(lifecycle_);
  return reset_gt_locked();
}

MemStatus IntelSklGt::reset_gt_locked() {
  if (state_ != State::Running) [[unlikely]] return MemStatus::NotReady;
  failed_step_ = SklGtStep::None;
  close_lanes(true);    // what is on the engines now is lost with the reset
  power_down();
  SklGtStep step = SklGtStep::None;
  MemStatus st = reprogram_after_reset(&step);
  if (st != MemStatus::Ok) [[unlikely]] return fail(step, st);
  st = load_kernel_contexts();
  if (st != MemStatus::Ok) [[unlikely]] return fail(SklGtStep::KernelContexts, st);
  st = power_up();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  __atomic_store_n(&lost_engines_, 0u, __ATOMIC_RELEASE);
  open_lanes();
  // The GuC was reset with the GT (GDRST bit 0 covers every domain): it is loaded again.
  if (uc_) uc_running(uc_->after_gt_reset());
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- the display unit (12, 14)

MemStatus IntelSklGt::set_display(IIntelSklDisplayLink* link) {
  if (!interrupts_) return link == nullptr ? MemStatus::Ok : MemStatus::NotReady;
  interrupts_->set_display(link);
  return MemStatus::Ok;
}

void IntelSklGt::defer_interrupts(uint32_t master) {
  if (interrupts_) interrupts_->defer(master);
}

void IntelSklGt::request_display_service() {
  if (interrupts_) interrupts_->request_display_service();
}

bool IntelSklGt::stolen_allocatable_range(uint64_t* start, uint64_t* bytes) const {
  if (resources_.vgpu) {   // 15.8: a guest has no stolen memory of its own
    *start = *bytes = 0;
    return false;
  }
  return stolen_allocatable(layout_, start, bytes);
}

}  // namespace hardware::intel_skl
