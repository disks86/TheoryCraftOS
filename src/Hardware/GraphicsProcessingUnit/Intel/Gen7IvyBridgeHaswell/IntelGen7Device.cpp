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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7ResidualClear.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr Engine kEngines[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};
constexpr uint64_t kPage = 4096;
constexpr uint32_t kBindChunk = 64;   // GGTT entries per bind_raw call

constexpr uint32_t index_of(Engine engine) { return static_cast<uint32_t>(engine); }

}  // namespace

const char* gen7_device_step_name(Gen7DeviceStep step) {
  switch (step) {
    case Gen7DeviceStep::None: return "none";
    case Gen7DeviceStep::Arguments: return "platform incomplete";
    case Gen7DeviceStep::Resources: return "bus resources";
    case Gen7DeviceStep::Unclaimed: return "unclaimed-access register";
    case Gen7DeviceStep::Parts: return "parts";
    case Gen7DeviceStep::Gt: return "GT bring-up";
    case Gen7DeviceStep::Stolen: return "stolen memory";
    case Gen7DeviceStep::Power: return "power management";
    case Gen7DeviceStep::Running: return "running";
  }
  return "unknown";
}

IntelGen7Device::IntelGen7Device(const Gen7Variant& variant, const Gen7DevicePlatform& platform)
    : variant_(variant),
      platform_(platform),
      time_(*platform.time),
      allocator_(*platform.allocator),
      bar_(*platform.registers),
      forcewake_(bar_, time_, {mem_device(variant)}),
      uncore_(bar_, time_, forcewake_, mem_device(variant)),
      mmio_(uncore_),
      raw_(bar_),
      tlb_(uncore_),
      ggtt_(*platform.gtt, uncore_, tlb_, allocator_),
      fences_(uncore_),
      slots_(ggtt_),
      mailbox_(bar_, time_, mem_device(variant)),
      sideband_transport_(bar_, time_),
      sideband_(sideband_transport_),
      unclaimed_(variant),
      irq_bar_(bar_) {}

IntelGen7Device::~IntelGen7Device() { shutdown(); }

MemStatus IntelGen7Device::fail(Gen7DeviceStep step, MemStatus status) {
  failed_step_ = step;
  failed_status_ = status;
  return status;
}

// ---------------------------------------------------------------- bring-up

MemStatus IntelGen7Device::make_parts() {
  if (!variant_.byt()) pcode_.emplace(mailbox_, variant_);
  IntelGen7Pcode* pcode = pcode_.has_value() ? &pcode_.value() : nullptr;
  intel_mem::IIntelMemSideband* sideband = variant_.byt() ? &sideband_ : nullptr;
  rps_.emplace(mmio_, time_, variant_, pcode, sideband);
  reset_.emplace(mmio_, time_, variant_);
  rings_.emplace(mmio_, time_, reset_.value(), variant_);
  Gen7InterruptConfig irq;
  irq.own_tree = true;        // no display unit attached (status file H1): this object owns the master enable
  irq.pch = variant_.ivb();   // Ivy Bridge always sits next to a PCH (section 14 step 1)
  interrupts_.emplace(irq_bar_, mmio_, variant_, irq);
  remap_.emplace(variant_);
  if (variant_.byt()) s0ix_.emplace(raw_, time_, variant_);
  const MemStatus scratch = ppgtt_scratch_.initialize(variant_, allocator_);
  if (scratch != MemStatus::Ok) [[unlikely]] return scratch;
  ppgtt_.emplace(variant_, allocator_, slots_, ppgtt_scratch_);
  if (!ggtt_scratch_page_.allocate(allocator_, kPage)) [[unlikely]] return MemStatus::OutOfMemory;
  return MemStatus::Ok;
}

MemStatus IntelGen7Device::initialize() {
  if (made_) [[unlikely]] return MemStatus::Busy;
  made_ = true;
  if (!platform_.registers || !platform_.gtt || !platform_.config) [[unlikely]] return fail(Gen7DeviceStep::Arguments, MemStatus::BadArgument);

  // Step 1.
  MemStatus st = probe_resources(variant_, *platform_.config, uncore_, platform_.virtualized, &resources_);
  if (st != MemStatus::Ok) [[unlikely]] return fail(Gen7DeviceStep::Resources, st);
  variant_.edram = resources_.edram;
  // Step 2's last part (FPGA_DBG and CLAIM_ER are outside the wells).
  if (unclaimed_.supported()) {
    st = unclaimed_.clear(raw_);
    if (st != MemStatus::Ok) [[unlikely]] return fail(Gen7DeviceStep::Unclaimed, st);
  }
  st = make_parts();
  if (st != MemStatus::Ok) [[unlikely]] return fail(Gen7DeviceStep::Parts, st);

  // Steps 2 to 11.
  intel_mem::IntelMemGtParts parts;
  parts.uncore = &uncore_;
  parts.ggtt = &ggtt_;
  parts.fences = &fences_;
  mem_gt_.emplace(mem_device(variant_), parts, static_cast<intel_mem::IIntelMemGtHooks&>(*this));
  intel_mem::IntelMemGtConfig config;
  config.stolen.device = platform_.config;
  config.stolen.aperture_bytes = resources_.aperture.bytes;
  config.stolen.virtualized = platform_.virtualized;
  config.ggtt.mappable_bytes = resources_.mappable_bytes;
  config.ggtt.scratch_bus = ggtt_scratch_page_.bus();
  config.engines = engine_set(variant_);
  st = mem_gt_.value().initialize(config);
  if (st != MemStatus::Ok) [[unlikely]] return fail(Gen7DeviceStep::Gt, st);

  // Stolen memory (section 4) and the Bay Trail power context (section 15 RC6 step 1).
  st = stolen_.initialize(mem_gt_.value().stolen());
  if (st == MemStatus::Ok && variant_.byt()) {
    bool from_firmware = false;
    st = stolen_.power_context(variant_, uncore_, &power_context_, &from_firmware);
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)mem_gt_.value().stop();
    return fail(Gen7DeviceStep::Stolen, st);
  }

  // Step 12.
  rc6_.emplace(uncore_, variant_, power_context_);
  Gen7PowerConfig power_config;
  power_config.cpu_max_mhz = platform_.cpu_max_mhz;
  power_.emplace(variant_, mmio_, time_, rc6_.value(), rps_.value(), pcode_.has_value() ? &pcode_.value() : nullptr,
                 variant_.byt() ? &sideband_ : nullptr, static_cast<IIntelGen7RpsEvents*>(this), power_config);
  st = power_.value().power_up();
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)mem_gt_.value().stop();
    return fail(Gen7DeviceStep::Power, st);
  }
  pmu_.emplace(raw_, variant_, &rps_.value(), &rc6_.value());

  last_activity_us_ = last_tick_us_ = time_.now_us();
  failed_step_ = Gen7DeviceStep::Running;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

void IntelGen7Device::shutdown() {
  const bool was = running() || suspended_;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  if (!was) return;
  if (power_.has_value() && power_.value().up()) (void)power_.value().power_down();
  if (mem_gt_.has_value() && mem_gt_.value().running()) (void)mem_gt_.value().stop();
  suspended_ = false;
}

// Section 4 step 4: the engines the firmware may have left running are stopped and the GT reset (also on resume: step 4 is part of
// "steps 2 to 10").
MemStatus IntelGen7Device::load_firmware(bool) { return reset_.value().reset_full(); }

MemStatus IntelGen7Device::make_engine_memory() {
  MemStatus st = allocate(static_cast<uint32_t>(kPage), Gen7Usage::Uncached, &scratch_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const uint32_t* pages[kEngineCount] = {};
  for (Engine e : kEngines) {
    if (!has_engine(variant_, e)) continue;
    const uint32_t i = index_of(e);
    st = allocate(static_cast<uint32_t>(kPage), Gen7Usage::Shared, &status_objects_[i]);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = allocate(kKernelRingBytes, Gen7Usage::Uncached, &ring_objects_[i]);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    memory_.status_page[i] = status_objects_[i].ggtt;
    memory_.ring[i] = ring_objects_[i].ggtt;
    st = rings_mem_[i].init(ring_objects_[i].cpu.cast<uint32_t>(), ring_objects_[i].ggtt, mem_device(variant_), true);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    pages[i] = status_objects_[i].cpu.cast<uint32_t>().data();
  }
  memory_.ring_size = kKernelRingBytes;
  const ResidualClearLayout layout = residual_clear_layout(variant_);
  st = allocate(layout.total, Gen7Usage::Uncached, &residual_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = build_residual_clear(variant_, residual_.ggtt, residual_.cpu.cast<uint32_t>());
  if (st != MemStatus::Ok) [[unlikely]] return st;
  driver::dma_clean(residual_.cpu);

  pages_.emplace(pages);
  completion_.emplace(pages_.value(), &interrupts_.value(), variant_);
  pipe_control_.emplace(variant_, scratch_.ggtt + kScratchFlushOffset);
  commands_.emplace(variant_, scratch_.ggtt, &pipe_control_.value());
  requests_.emplace(commands_.value(), variant_);
  gt_hooks_.emplace(mmio_, rings_.value(), ppgtt_.value(), static_cast<IIntelGen7GtStages&>(*this), variant_, memory_,
                    platform_.gt_options);
  default_context_.emplace(variant_, mmio_, commands_.value(), static_cast<IIntelGen7GgttObjects&>(*this),
                           static_cast<IIntelGen7RenderRing&>(*this), allocator_);
  hang_.emplace(allocator_, mmio_, time_, variant_, completion_.value(), reset_.value(), static_cast<IIntelGen7ResetHooks&>(*this),
                static_cast<IIntelGen7HangHooks&>(*this));
  return MemStatus::Ok;
}

MemStatus IntelGen7Device::start_engines(bool resume) {
  if (!resume) {
    const MemStatus st = make_engine_memory();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  } else {
    // The rings restart empty at offset 0 (the engines were idle before suspend).
    for (Engine e : kEngines)
      if (has_engine(variant_, e)) (void)rings_mem_[index_of(e)].reset(0);
  }
  reset_engine_state();
  const MemStatus st = gt_hooks_.value().start_engines(resume);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Every engine loaded the aliasing PPGTT at its bring-up.
  for (Engine e : kEngines) {
    EngineQueue& q = queue(e);
    q.space = &ppgtt_.value();
    q.space_generation = ppgtt_.value().generation();
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7Device::apply_workarounds(bool resume) {
  if (!gt_hooks_.has_value()) [[unlikely]] return MemStatus::NotReady;
  return gt_hooks_.value().apply_workarounds(resume);
}

MemStatus IntelGen7Device::create_golden_contexts() {
  if (!gt_hooks_.has_value()) [[unlikely]] return MemStatus::NotReady;
  return gt_hooks_.value().create_golden_contexts();
}

void IntelGen7Device::stop_engines() {
  if (gt_hooks_.has_value()) gt_hooks_.value().stop_engines();
}

MemStatus IntelGen7Device::enable_interrupts() {
  const MemStatus st = interrupts_.value().reset();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return interrupts_.value().enable();
}

void IntelGen7Device::disable_interrupts() { (void)interrupts_.value().reset(); }

MemStatus IntelGen7Device::create_default_context() { return default_context_.value().create(); }

void IntelGen7Device::reset_engine_state() {
  for (EngineQueue& q : queues_) {
    q.first = q.count = 0;
    q.space = nullptr;
    q.space_generation = 0;
  }
  current_image_ = 0;
  force_reload_ = false;
  if (pipe_control_.has_value()) pipe_control_.value().restart();
}

// ---------------------------------------------------------------- GGTT objects

MemStatus IntelGen7Device::bind_object(const Object& object, Gen7Usage usage) {
  uint64_t entries[kBindChunk];
  const uint64_t pages = object.bytes / kPage;
  for (uint64_t first = 0; first < pages; first += kBindChunk) {
    const uint64_t left = pages - first;
    const uint32_t count = static_cast<uint32_t>(left < kBindChunk ? left : kBindChunk);
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t entry = 0;
      const MemStatus st = encode_pte(variant_, object.memory.bus() + (first + i) * kPage, usage, false, false, &entry);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      entries[i] = entry;
    }
    const MemStatus st = ggtt_.bind_raw(object.ggtt + first * kPage, ArrayView<const uint64_t>(entries, count));
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7Device::allocate(uint32_t bytes, Gen7Usage usage, Gen7GgttObject* out) {
  return allocate_placed(bytes, usage, intel_mem::GgttPlacement{}, out, nullptr);
}

MemStatus IntelGen7Device::allocate_scanout(uint32_t bytes, uint64_t alignment, Gen7GgttObject* out, uint64_t* bus) {
  if (alignment < kPage || (alignment & (alignment - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::GgttPlacement placement;
  placement.mappable = true;   // CPU writes through the aperture and fences reach only the mappable range
  placement.cache = scanout_cache_level(variant_);
  placement.alignment = alignment;
  return allocate_placed(bytes, Gen7Usage::Scanout, placement, out, bus);
}

MemStatus IntelGen7Device::allocate_placed(uint32_t bytes, Gen7Usage usage, const intel_mem::GgttPlacement& placement,
                                           Gen7GgttObject* out, uint64_t* bus) {
  if (bytes == 0 || bytes > UINT32_MAX - (kPage - 1) || static_cast<uint32_t>(usage) >= static_cast<uint32_t>(Gen7Usage::Count))
      [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t rounded = static_cast<uint32_t>((uint64_t{bytes} + kPage - 1) & ~(kPage - 1));
  kernel::ScopedMutex lock(objects_mutex_);
  Object* slot = nullptr;
  uint32_t index = 0;
  for (Object& o : objects_) {
    if (!o.used) {
      slot = &o;
      break;
    }
    ++index;
  }
  if (!slot) [[unlikely]] return MemStatus::NoSpace;
  if (!slot->memory.allocate(allocator_, rounded, kPage)) [[unlikely]] return MemStatus::OutOfMemory;
  uint64_t address = 0;
  MemStatus st = ggtt_.allocate(rounded, placement, &address);
  if (st == MemStatus::Ok && address > UINT32_MAX - rounded) [[unlikely]] {   // (the Gen7 GGTT is at most 2 GiB)
    (void)ggtt_.release(address);
    st = MemStatus::NoSpace;
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    slot->memory.release();
    return st;
  }
  slot->ggtt = static_cast<uint32_t>(address);
  slot->bytes = rounded;
  st = bind_object(*slot, usage);
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_.release(address);
    slot->memory.release();
    return st;
  }
  slot->used = true;
  if (usage == Gen7Usage::Scanout) slot->memory.clean();   // the zeroed pages reach memory before a plane fetches them
  out->ggtt = slot->ggtt;
  out->cpu = slot->memory.view();
  out->handle = uint64_t{index} + 1;
  if (bus) *bus = slot->memory.bus();
  return MemStatus::Ok;
}

void IntelGen7Device::release(const Gen7GgttObject& object) {
  if (object.handle == 0 || object.handle > kMaxObjects) [[unlikely]] return;
  kernel::ScopedMutex lock(objects_mutex_);
  Object& o = objects_[object.handle - 1];
  if (!o.used || o.ggtt != object.ggtt) [[unlikely]] return;
  (void)ggtt_.release(o.ggtt);   // (its entries go back to the scratch page first)
  o.memory.release();
  o.used = false;
  o.ggtt = o.bytes = 0;
}

uint32_t IntelGen7Device::objects_in_use() const {
  kernel::ScopedMutex lock(objects_mutex_);
  uint32_t n = 0;
  for (const Object& o : objects_) n += o.used;
  return n;
}

bool IntelGen7Device::copy_gpu_memory(uint32_t ggtt, uint32_t bytes, ByteBuffer& out) {
  kernel::ScopedMutex lock(objects_mutex_);
  for (const Object& o : objects_) {
    if (!o.used || ggtt < o.ggtt) continue;
    const uint32_t offset = ggtt - o.ggtt;
    if (offset >= o.bytes || bytes > o.bytes - offset) continue;
    driver::dma_invalidate(o.memory.view().subview(offset, bytes));
    return out.append(ConstByteView(o.memory.view().subview(offset, bytes)));
  }
  return false;   // not one of the GT's objects: no CPU view is known for it
}

// ---------------------------------------------------------------- submission

void IntelGen7Device::queue_push(Engine engine, uint64_t fence, uint32_t end) {
  EngineQueue& q = queue(engine);
  const uint32_t at = (q.first + q.count) % kMaxTrackedRequests;
  q.fence[at] = fence;
  q.end[at] = end;
  ++q.count;
  q.last_fence = fence;
}

void IntelGen7Device::retire_locked(Engine engine) {
  EngineQueue& q = queue(engine);
  if (q.count == 0) return;
  const uint64_t done = completion_.value().update(engine);
  uint32_t head = 0;
  bool moved = false;
  while (q.count > 0 && q.fence[q.first] <= done) {
    head = q.end[q.first];
    moved = true;
    q.first = (q.first + 1) % kMaxTrackedRequests;
    --q.count;
  }
  if (moved) (void)rings_mem_[index_of(engine)].set_head(head);
}

MemStatus IntelGen7Device::write_tail(Engine engine) {
  const uint32_t i = index_of(engine);
  if (!mmio_.write32(engine_base(engine) + reg::kRingTail, rings_mem_[i].tail())) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

void IntelGen7Device::unpark_locked() {
  last_activity_us_ = time_.now_us();
  if (!__atomic_load_n(&parked_, __ATOMIC_ACQUIRE)) return;
  (void)power_.value().unpark();   // (a failure leaves RPS and RC6 where they are: the GT still runs)
  __atomic_store_n(&parked_, false, __ATOMIC_RELEASE);
}

MemStatus IntelGen7Device::submit_locked(const Gen7Submit& request, bool track, uint64_t* fence, Gen7RequestSpan* span) {
  const Engine e = request.engine;
  if (!valid_engine(e)) [[unlikely]] return MemStatus::BadArgument;
  if (e != Engine::Render && (request.context_image != 0 || request.l3_generation != nullptr || request.sol_reset)) [[unlikely]]
    return MemStatus::BadArgument;
  if (lost_ || (hang_.has_value() && hang_.value().lost())) [[unlikely]] return MemStatus::Dead;
  if (request.hang && !admit(*request.hang)) [[unlikely]] return MemStatus::Busy;
  retire_locked(e);
  EngineQueue& q = queue(e);
  if (q.count >= kMaxTrackedRequests) return MemStatus::NoSpace;
  if (track && hang_.value().in_flight(e) >= kMaxTrackedRequests) {
    hang_.value().retire();
    if (hang_.value().in_flight(e) >= kMaxTrackedRequests) return MemStatus::NoSpace;
  }
  if (power_.has_value()) unpark_locked();

  const uint32_t i = index_of(e);
  Gen7Request r;
  r.engine = e;
  r.status_page = memory_.status_page[i];
  const IntelGen7Ppgtt* space = request.space ? request.space : &ppgtt_.value();
  const uint64_t generation = space->generation();
  if (q.space != space || q.space_generation != generation) {
    r.switch_address_space = true;
    r.pp_dir = space->pp_dir();
  }

  ContextSwitch context;
  L3RemapSlice slices[kL3MaxSlices];
  uint64_t l3_now = 0;
  uint32_t l3_pending = 0;
  const uint32_t default_image = default_context_.value().ready() ? default_context_.value().image_ggtt() : 0;
  const uint32_t image = request.context_image != 0 ? request.context_image : default_image;
  if (e == Engine::Render && image != 0) {
    if (request.l3_generation) l3_pending = remap_.value().pending(*request.l3_generation, slices, &l3_now);
    if (image != current_image_ || force_reload_ || l3_pending != 0) {
      context.image = image;
      context.image_valid = request.context_image != 0 ? request.context_image_valid : true;
      context.force_reload = force_reload_ && image == current_image_;
      context.default_image = default_image;
      context.l3_remap = ArrayView<const L3RemapSlice>(slices, l3_pending);
      r.context = &context;
      // Section 10 "Residual clear": between two unprivileged contexts the old one's state is cleared first.
      const bool from_user = current_image_ != 0 && current_image_ != default_image;
      if (from_user && request.context_image != 0 && image != current_image_ && default_image != 0) {
        residual_clear_.batch = residual_.ggtt;
        residual_clear_.kernel_pp_dir = ppgtt_.value().pp_dir();
        residual_clear_.default_image = default_image;
        r.residual_clear = &residual_clear_;
        r.switch_address_space = true;   // the clear runs in the kernel's space; the request's own space is loaded again
        r.pp_dir = space->pp_dir();
      }
    }
  }
  r.sol_reset = request.sol_reset;
  r.batches = request.batches;

  const uint64_t f = completion_.value().next(e);
  r.seqno = IntelGen7Completion::seqno(f);
  Gen7RequestSpan sp;
  MemStatus st = requests_.value().emit(rings_mem_[i], r, &sp);
  if (st == MemStatus::NoSpace) {
    // (the fence number is skipped: the next breadcrumb signals past it, and nobody holds it)
    return st;
  }
  if (st != MemStatus::Ok) [[unlikely]] return st;
  queue_push(e, f, sp.end);
  q.space = space;
  q.space_generation = generation;
  if (r.context) {
    current_image_ = image;
    force_reload_ = false;
    if (l3_pending != 0) *request.l3_generation = l3_now;
  }
  if (track) {
    Gen7TrackedRequest t;
    t.fence = f;
    t.span = sp;
    t.context = request.hang;
    t.batch = request.report_batch;
    t.batch_bytes = request.report_batch_bytes;
    if (e == Engine::Render && image != 0) {
      t.context_image = image;
      t.context_image_bytes = default_context_.value().image_bytes();
    }
    (void)hang_.value().track(e, t);   // (room was checked above, and fences only grow)
  }
  *fence = f;
  if (span) *span = sp;
  // The request is in the ring either way; when TAIL could not be written it runs with the next request's TAIL write.
  return write_tail(e);
}

MemStatus IntelGen7Device::submit(const Gen7Submit& request, uint64_t* fence) {
  if (!running()) [[unlikely]] return MemStatus::NotReady;
  kernel::ScopedMutex lock(submit_mutex_);
  return submit_locked(request, true, fence, nullptr);
}

driver::FenceStatus IntelGen7Device::wait(Engine engine, uint64_t fence, uint64_t timeout_us) {
  if (!completion_.has_value()) [[unlikely]] return driver::FenceStatus::TimedOut;
  return completion_.value().wait(engine, fence, timeout_us);
}

bool IntelGen7Device::finished(Engine engine, uint64_t fence) const {
  return completion_.has_value() && completion_.value().finished(engine, fence);
}

// Step 11's recording (and the suspend switch): the commands, then the breadcrumb, then a wait.
MemStatus IntelGen7Device::run(ArrayView<const uint32_t> commands) {
  const Engine e = Engine::Render;
  uint64_t fence = 0;
  {
    kernel::ScopedMutex lock(submit_mutex_);
    retire_locked(e);
    intel_mem::IntelMemRing& ring = rings_mem_[index_of(e)];
    if (commands.size() > IntelGen7Requests::kMaxDwords) [[unlikely]] return MemStatus::NoSpace;
    intel_mem::IntelMemCommandWriter w;
    MemStatus st = ring.begin(static_cast<uint32_t>(commands.size()) + IntelGen7Commands::breadcrumb_dwords(e), &w);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (!w.emit(commands)) [[unlikely]] {
      ring.abandon();
      return MemStatus::NoSpace;
    }
    fence = completion_.value().next(e);
    st = commands_.value().breadcrumb(w, e, memory_.status_page[index_of(e)], IntelGen7Completion::seqno(fence));
    if (st != MemStatus::Ok) [[unlikely]] {
      ring.abandon();
      return st;
    }
    st = ring.commit(w);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    queue_push(e, fence, ring.tail());
    st = write_tail(e);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  switch (completion_.value().wait(e, fence, kRunTimeoutUs)) {
    case driver::FenceStatus::Done: break;
    case driver::FenceStatus::Failed: return MemStatus::Invalid;
    case driver::FenceStatus::TimedOut: return MemStatus::Timeout;
  }
  kernel::ScopedMutex lock(submit_mutex_);
  retire_locked(e);
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- reset and hang hooks

MemStatus IntelGen7Device::reinit_gt() {
  if (!gt_hooks_.has_value()) [[unlikely]] return MemStatus::NotReady;
  return gt_hooks_.value().reinit_gt();
}

MemStatus IntelGen7Device::bring_up_engine(Engine engine, uint32_t head) {
  if (!gt_hooks_.has_value() || !valid_engine(engine)) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemRing& ring = rings_mem_[index_of(engine)];
  MemStatus st = ring.set_head(head);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = gt_hooks_.value().restart_engine(engine, head);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  EngineQueue& q = queue(engine);
  q.space = &ppgtt_.value();   // the bring-up loads the aliasing PPGTT
  q.space_generation = ppgtt_.value().generation();
  if (engine == Engine::Render) {
    current_image_ = 0;   // the hardware's context state is gone
    pipe_control_.value().restart();
  }
  // The innocent requests after `head` run again.
  return ring.tail() != head ? write_tail(engine) : MemStatus::Ok;
}

MemStatus IntelGen7Device::restore_fences() { return fences_.restore(); }

MemStatus IntelGen7Device::restore_l3_remap() {
  if (forcewake_.get(forcewake_.domains()) != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  MemStatus st = remap_.value().restore(bar_, variant_);
  forcewake_.put(forcewake_.domains());
  if (st == MemStatus::Unsupported) st = MemStatus::Ok;   // Bay Trail has no L3 parity slices
  return st;
}

MemStatus IntelGen7Device::restore_interrupts() { return interrupts_.value().enable(); }

MemStatus IntelGen7Device::power_up() { return power_.has_value() ? power_.value().power_up() : MemStatus::Ok; }

intel_mem::IntelMemRing* IntelGen7Device::ring(Engine engine) {
  return valid_engine(engine) && gt_hooks_.has_value() ? &rings_mem_[index_of(engine)] : nullptr;
}

MemStatus IntelGen7Device::submit_heartbeat(Engine engine, Gen7TrackedRequest* out) {
  Gen7Submit beat;
  beat.engine = engine;
  uint64_t fence = 0;
  Gen7RequestSpan span;
  const MemStatus st = submit_locked(beat, false, &fence, &span);
  if (st != MemStatus::Ok && fence == 0) return st;
  *out = Gen7TrackedRequest{};
  out->fence = fence;
  out->span = span;
  return st;
}

void IntelGen7Device::set_rps_events(uint16_t events) { interrupts_.value().set_rps_events(events); }

// ---------------------------------------------------------------- interrupts and periodic work

bool IntelGen7Device::interrupt() {
  if (!running()) return false;
  pmu_.value().count_interrupt();
  // The display owns the tree: its handler runs in the thread half (the vector is the device's own, so it is claimed unread).
  if (!interrupts_.value().own_tree()) return true;
  return interrupts_.value().handle();
}

MemStatus IntelGen7Device::attach_display(IIntelGen7DisplayHandler& handler) {
  if (!running()) [[unlikely]] return MemStatus::NotReady;
  kernel::ScopedMutex lock(display_mutex_);
  if (display_) [[unlikely]] return MemStatus::Busy;
  const MemStatus st = interrupts_.value().give_tree_to_display();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  display_ = &handler;
  return MemStatus::Ok;
}

void IntelGen7Device::detach_display() {
  kernel::ScopedMutex lock(display_mutex_);
  display_ = nullptr;
}

MemStatus IntelGen7Device::release_display_tree() {
  if (!interrupts_.has_value()) [[unlikely]] return MemStatus::NotReady;
  {
    kernel::ScopedMutex lock(display_mutex_);
    if (display_) [[unlikely]] return MemStatus::Busy;   // detach_display() first
  }
  // Also when the GT owns the tree already: a failed display bring-up may have written DEIER = 0 behind it.
  return interrupts_.value().take_tree_back();
}

bool IntelGen7Device::display_attached() const {
  kernel::ScopedMutex lock(display_mutex_);
  return display_ != nullptr;
}

void IntelGen7Device::service() {
  if (!running()) return;
  if (!interrupts_.value().own_tree()) {
    // Section 14's handler in DisplayLegacy's order (it calls the GT step); without the display's handler the GT step alone.
    kernel::ScopedMutex lock(display_mutex_);
    if (display_) {
      (void)display_->display_interrupt();
    } else {
      (void)interrupts_.value().gt_interrupt(0);
    }
  }
  const Gen7InterruptEvents events = interrupts_.value().take_events();
  if (events.dead) [[unlikely]] {
    lost_ = true;
    return;
  }
  completion_.value().on_events(events);
  if (events.parity != 0) {
    if (forcewake_.get(forcewake_.domains()) == intel_mem::ForcewakeStatus::Ok) {
      L3ParityReport report;
      const MemStatus st = interrupts_.value().run_parity(bar_, events.parity, &report);
      forcewake_.put(forcewake_.domains());
      if (st == MemStatus::Ok) {
        for (uint32_t i = 0; i < report.count && i < kL3MaxSlices; ++i) {
          (void)remap_.value().add_error(report.errors[i]);   // (NoSpace: the bank already has two remapped rows)
          __atomic_add_fetch(&parity_errors_, 1u, __ATOMIC_ACQ_REL);
        }
      }
    }
  }
  if (events.rps != 0) {
    (void)rps_.value().on_events(events.rps);
    interrupts_.value().rps_work_done();
  }
}

void IntelGen7Device::tick() {
  if (!running()) return;
  const uint64_t now = time_.now_us();
  const uint64_t period_us = now > last_tick_us_ ? now - last_tick_us_ : 0;
  last_tick_us_ = now;
  (void)pmu_.value().sample(period_us * 1000, !__atomic_load_n(&parked_, __ATOMIC_ACQUIRE));
  if (!submit_mutex_.try_lock()) {
    for (Engine e : kEngines)
      if (has_engine(variant_, e)) hang_.value().note_missed_tick(e);
    return;
  }
  bool busy = false;
  for (Engine e : kEngines) {
    if (!has_engine(variant_, e)) continue;
    retire_locked(e);
    busy |= queue(e).count != 0;
  }
  if (busy) {
    // The recovery runs with every well held (section 15 step 1).
    const bool held = forcewake_.get(forcewake_.domains()) == intel_mem::ForcewakeStatus::Ok;
    if (hang_.value().tick() == MemStatus::Dead) [[unlikely]] lost_ = true;
    if (held) forcewake_.put(forcewake_.domains());
  } else {
    hang_.value().retire();
    if (!__atomic_load_n(&parked_, __ATOMIC_ACQUIRE) && now - last_activity_us_ >= kParkAfterUs &&
        power_.value().park() == MemStatus::Ok)
      __atomic_store_n(&parked_, true, __ATOMIC_RELEASE);
  }
  submit_mutex_.unlock();
}

// ---------------------------------------------------------------- suspend and resume

MemStatus IntelGen7Device::wait_idle(uint64_t timeout_us) {
  for (Engine e : kEngines) {
    if (!has_engine(variant_, e)) continue;
    uint64_t last = 0;
    {
      kernel::ScopedMutex lock(submit_mutex_);
      last = queue(e).last_fence;
    }
    if (last == 0) continue;
    if (completion_.value().wait(e, last, timeout_us) == driver::FenceStatus::TimedOut) [[unlikely]] return MemStatus::Timeout;
  }
  return MemStatus::Ok;
}

// Section 18 item 20: the render engine switched to the default context, so that the user context's state is saved in its image.
MemStatus IntelGen7Device::switch_to_default_context() {
  uint64_t fence = 0;
  {
    kernel::ScopedMutex lock(submit_mutex_);
    const uint32_t image = default_context_.value().image_ggtt();
    if (!default_context_.value().ready() || current_image_ == image) return MemStatus::Ok;
    Gen7Submit to_default;
    const MemStatus st = submit_locked(to_default, true, &fence, nullptr);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return completion_.value().wait(Engine::Render, fence, kRunTimeoutUs) == driver::FenceStatus::Done ? MemStatus::Ok : MemStatus::Timeout;
}

MemStatus IntelGen7Device::suspend() {
  if (!running() || suspended_) [[unlikely]] return MemStatus::NotReady;
  MemStatus st = wait_idle(kIdleTimeoutUs);
  if (st == MemStatus::Ok) st = switch_to_default_context();
  if (st == MemStatus::Ok) st = wait_idle(kIdleTimeoutUs);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  (void)power_.value().power_down();
  (void)rc6_.value().suspend();   // the last residency sample
  st = mem_gt_.value().suspend();
  if (st == MemStatus::Ok && s0ix_.has_value()) {
    st = s0ix_.value().suspend();
    if (st != MemStatus::Ok) [[unlikely]] (void)mem_gt_.value().resume();
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    // Back to running as before.
    rc6_.value().resume();
    if (mem_gt_.value().running() && power_.value().power_up() == MemStatus::Ok) __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
    else lost_ = true;
    return st;
  }
  suspended_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Device::resume() {
  if (!suspended_) [[unlikely]] return MemStatus::NotReady;
  suspended_ = false;
  MemStatus st = s0ix_.has_value() ? s0ix_.value().resume(false) : MemStatus::Ok;
  if (st == MemStatus::Ok) st = mem_gt_.value().resume();   // steps 2 to 10, the GGTT and the fence registers
  if (st != MemStatus::Ok) [[unlikely]] {
    lost_ = true;
    return st;
  }
  rc6_.value().resume();
  st = power_.value().power_up();
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)mem_gt_.value().stop();
    lost_ = true;
    return st;
  }
  (void)restore_l3_remap();   // (also loaded again by each context's next switch)
  __atomic_store_n(&parked_, false, __ATOMIC_RELEASE);
  last_activity_us_ = last_tick_us_ = time_.now_us();
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
