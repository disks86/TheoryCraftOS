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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"

namespace hardware::intel_gen6 {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr Engine kEngines[kEngineCount] = {Engine::Render, Engine::Video, Engine::Blitter};   // 7.3 step 6: RCS, VCS, BCS
constexpr uint64_t kPage = IntelGen6Gt::kPage;

constexpr uint64_t page_round_up(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
constexpr uint32_t index_of(Engine engine) { return static_cast<uint32_t>(engine); }

intel_mem::RpsConfig ring_table_config() {
  intel_mem::RpsConfig c;
  c.clock.millihertz = kTimestampHz * 1000;
  return c;
}

}  // namespace

uint64_t context_image_bytes(uint32_t cxt_size, bool per_process_gtt) {
  const uint64_t ring = (cxt_size >> 18) & 0x3Fu, extended = (cxt_size >> 6) & 0x3Fu, pipeline = cxt_size & 0x3Fu;
  uint64_t bytes = page_round_up((ring + extended + pipeline) * 64u);
  const uint64_t minimum = per_process_gtt ? 11 * kPage : kPage;
  return bytes < minimum ? minimum : bytes;
}

intel_mem::IntelMemForcewake::Config IntelGen6Gt::forcewake_config(const Identity& identity) {
  intel_mem::IntelMemForcewake::Config c;
  c.device = identity.device();
  return c;
}

InterruptOptions IntelGen6Gt::interrupt_options(const Identity& identity, const GtOptions& options) {
  InterruptOptions o;
  o.blitter = identity.blitter_usable();
  o.error_interrupts = options.error_interrupts;
  return o;
}

UniquePointer<IntelGen6Gt> IntelGen6Gt::create(const Identity& identity, const GtPlatform& platform, const GtOptions& options) {
  if (!platform.registers || !platform.gtt || !platform.config || !platform.time || !platform.allocator) [[unlikely]] return {};
  return UniquePointer<IntelGen6Gt>::make(*platform.allocator, identity, platform, options);
}

IntelGen6Gt::IntelGen6Gt(const Identity& identity, const GtPlatform& platform, const GtOptions& options)
    : identity_(identity),
      device_(identity.device()),
      platform_(platform),
      options_(options),
      forcewake_(*platform.registers, *platform.time, forcewake_config(identity)),
      uncore_(*platform.registers, *platform.time, forcewake_, device_),
      tlb_(uncore_),
      fences_(uncore_),
      mem_pcode_(*platform.registers, *platform.time, device_),
      pcode_(mem_pcode_),
      rc6_(uncore_, &mem_pcode_, rc6_config()),
      ring_table_(uncore_, &mem_pcode_, nullptr, ring_table_config()),
      setup_(uncore_),
      engines_(uncore_),
      interrupts_(uncore_, interrupt_options(identity, options)),
      rps_(uncore_, &pcode_, interrupts_),
      reset_(uncore_, engines_) {}

// The parts that refer to the GGTT go first.
IntelGen6Gt::~IntelGen6Gt() {
  gt_ = UniquePointer<intel_mem::IntelMemGt>();
  aliasing_ = UniquePointer<intel_mem::IntelMemAliasingPpgtt>();
  ggtt_ = UniquePointer<intel_mem::IntelMemGgtt>();
}

bool IntelGen6Gt::engine_in_use(Engine engine) const { return engine != Engine::Blitter || identity_.blitter_usable(); }

uint8_t IntelGen6Gt::engine_mask() const {
  uint8_t mask = 0;
  for (Engine engine : kEngines) {
    if (engine_in_use(engine)) mask = static_cast<uint8_t>(mask | (1u << index_of(engine)));
  }
  return mask;
}

uint32_t IntelGen6Gt::directory_base() const { return aliasing_ ? aliasing_->directory_base() : 0u; }

const intel_mem::StolenLayout& IntelGen6Gt::stolen() const {
  static constexpr intel_mem::StolenLayout kNone{};
  return gt_ ? gt_->stolen() : kNone;
}

bool IntelGen6Gt::running() const {
  kernel::ScopedMutex lock(life_);
  return gt_ && gt_->running();
}

intel_mem::GtStep IntelGen6Gt::failed_step() const {
  kernel::ScopedMutex lock(life_);
  return gt_ ? gt_->failed_step() : intel_mem::GtStep::None;
}

intel_mem::MemStatus IntelGen6Gt::failed_status() const {
  kernel::ScopedMutex lock(life_);
  return gt_ ? gt_->failed_status() : MemStatus::Ok;
}

void IntelGen6Gt::mark_lost() {
  kernel::ScopedMutex lock(memory_);
  reload_mask_ = engine_mask();
  context_lost_ = true;
}

// ---------------------------------------------------------------- life cycle

MemStatus IntelGen6Gt::initialize() {
  kernel::ScopedMutex lock(life_);
  if (options_.cpu_max_mhz == 0) [[unlikely]] return MemStatus::BadArgument;
  if (options_.ring_bytes < kPage || options_.ring_bytes > (2u << 20) || options_.ring_bytes % kPage != 0) [[unlikely]] return MemStatus::BadArgument;
  if (gt_ && (gt_->running() || gt_->suspended())) [[unlikely]] return MemStatus::Busy;
  allocators::IAllocator& allocator = *platform_.allocator;
  // A fresh GGTT (and the directory inside it) every time: the engine memory is bound into it again.
  gt_ = UniquePointer<intel_mem::IntelMemGt>();
  aliasing_ = UniquePointer<intel_mem::IntelMemAliasingPpgtt>();
  ggtt_ = UniquePointer<intel_mem::IntelMemGgtt>::make(allocator, *platform_.gtt, uncore_, tlb_, allocator);
  if (!ggtt_) [[unlikely]] return MemStatus::OutOfMemory;
  if (options_.per_process_gtt) {
    aliasing_ = UniquePointer<intel_mem::IntelMemAliasingPpgtt>::make(allocator, *ggtt_, uncore_, allocator);
    if (!aliasing_) [[unlikely]] return MemStatus::OutOfMemory;
  }
  if (!scratch_.valid() && !scratch_.allocate(allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  engine_memory_ready_ = false;
  rings_started_ = false;
  context_ggtt_ = 0;
  parked_ = false;
  set_default_context_ready(false);   // the image is bound anew and filled again by the request tracker

  intel_mem::IntelMemGtParts parts;
  parts.uncore = &uncore_;
  parts.ggtt = ggtt_.get();
  parts.aliasing = aliasing_.get();
  parts.fences = &fences_;
  parts.rc6 = &rc6_;
  // reset, interrupts and RPS are this unit's (IntelGen6Reset, IntelGen6Interrupts, IntelGen6Rps), run from the hooks.
  gt_ = UniquePointer<intel_mem::IntelMemGt>::make(allocator, device_, parts, *this);
  if (!gt_) [[unlikely]] return MemStatus::OutOfMemory;

  intel_mem::IntelMemGtConfig config;
  config.stolen.device = platform_.config;
  config.stolen.aperture_bytes = platform_.aperture_bytes;
  config.ggtt.mappable_bytes = platform_.aperture_bytes;
  config.ggtt.scratch_bus = scratch_.bus();   // 7.2 step 1: valid, LLC (IntelMemGgtt's Sandy Bridge scratch entry)
  config.ggtt.use_scratch = true;
  config.ggtt.preserve_start = options_.preserve_start;
  config.ggtt.preserve_bytes = options_.preserve_bytes;
  config.engines.render = 1;
  config.engines.video = 1;
  config.engines.copy = identity_.blitter_usable() ? 1 : 0;
  const MemStatus st = gt_->initialize(config);
  if (st == MemStatus::Ok) mark_lost();
  return st;
}

MemStatus IntelGen6Gt::stop() {
  kernel::ScopedMutex lock(life_);
  if (!gt_) [[unlikely]] return MemStatus::NotReady;
  return gt_->stop();
}

MemStatus IntelGen6Gt::suspend() {
  kernel::ScopedMutex lock(life_);
  if (!gt_) [[unlikely]] return MemStatus::NotReady;
  return gt_->suspend();
}

MemStatus IntelGen6Gt::resume() {
  kernel::ScopedMutex lock(life_);
  if (!gt_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus st = gt_->resume();
  if (st == MemStatus::Ok) {
    mark_lost();
    parked_ = false;   // RPS and RC6 were programmed anew, unparked
  }
  return st;
}

MemStatus IntelGen6Gt::recover(ResetReport* report) {
  kernel::ScopedMutex lock(life_);
  if (!gt_ || !gt_->running()) [[unlikely]] return MemStatus::NotReady;
  // Step 1: the engines' interrupts off; RPS and RC6 off (15.1: before reset).
  (void)rps_.disable();
  (void)rc6_.disable();
  (void)interrupts_.reset();
  // Steps 2 to 7.
  rings_started_ = false;
  for (EngineMemory& m : engines_mem_) m.started = false;
  MemStatus st = reset_.reset(engine_mask(), report);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Step 8: the fences (the GGTT survives a reset; after S3 resume() rewrites it).
  st = fences_.restore();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Step 9: 7.3 completely, the engines, interrupts, RPS, the ring table, RC6 last.
  st = setup_.apply(SetupOptions{options_.keep_firmware_swizzle, options_.per_process_gtt}, &setup_report_);
  if (st == MemStatus::Ok) st = start_rings();
  if (st == MemStatus::Ok) st = power_up_after_engines();
  if (st != MemStatus::Ok) [[unlikely]] {
    stop_engines();
    return st;
  }
  st = rc6_.enable();
  if (st != MemStatus::Ok && st != MemStatus::Unsupported && st != MemStatus::NotReady) [[unlikely]] {
    (void)rc6_.disable();
    stop_engines();
    return st;
  }
  mark_lost();
  parked_ = false;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- memory

MemStatus IntelGen6Gt::bind_locked(ArrayView<const uint64_t> pages, uint64_t physical, uint64_t bytes, CacheLevel cache,
                                   const intel_mem::GgttPlacement& placement, uint64_t* address) {
  *address = 0;
  if (!ggtt_ || !ggtt_->ready()) [[unlikely]] return MemStatus::NotReady;
  if (!pages.empty()) bytes = pages.size() * kPage;
  if (bytes == 0 || (bytes % kPage) != 0 || (pages.empty() && (physical % kPage) != 0)) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::GgttPlacement where = placement;
  where.cache = cache;
  uint64_t at = 0;
  MemStatus st = ggtt_->allocate(bytes, where, &at);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = pages.empty() ? ggtt_->bind_contiguous(at, physical, bytes, cache) : ggtt_->bind(at, pages, cache);
  if (st == MemStatus::Ok && aliasing_) {
    // 9.2: the same address in the PPGTT (2 GiB, which the GGTT never exceeds on this part).
    if (at > intel_mem::IntelMemAliasingPpgtt::kSpace - bytes) [[unlikely]] {
      st = MemStatus::NoSpace;
    } else if (pages.empty()) {
      st = aliasing_->map(at, physical, bytes, cache);
    } else {
      uint64_t mapped = 0;
      for (uint64_t page : pages) {
        st = aliasing_->map(at + mapped, page, kPage, cache);
        if (st != MemStatus::Ok) [[unlikely]] break;
        mapped += kPage;
      }
      if (st != MemStatus::Ok && mapped != 0) [[unlikely]] (void)aliasing_->unmap(at, mapped);
    }
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_->release(at);
    return st;
  }
  *address = at;
  return MemStatus::Ok;
}

MemStatus IntelGen6Gt::bind(ArrayView<const uint64_t> pages, CacheLevel cache, const intel_mem::GgttPlacement& placement, uint64_t* address) {
  if (pages.empty()) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(memory_);
  return bind_locked(pages, 0, 0, cache, placement, address);
}

MemStatus IntelGen6Gt::bind_contiguous(uint64_t physical, uint64_t bytes, CacheLevel cache, const intel_mem::GgttPlacement& placement,
                                       uint64_t* address) {
  kernel::ScopedMutex lock(memory_);
  return bind_locked({}, physical, page_round_up(bytes), cache, placement, address);
}

MemStatus IntelGen6Gt::unbind(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex lock(memory_);
  if (!ggtt_ || !ggtt_->ready()) [[unlikely]] return MemStatus::NotReady;
  const uint64_t size = page_round_up(bytes);
  if (size == 0 || (address % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (aliasing_) {
    const MemStatus st = aliasing_->unmap(address, size);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return ggtt_->release(address);
}

bool IntelGen6Gt::consume_directory_reload(Engine engine) {
  kernel::ScopedMutex lock(memory_);
  if (aliasing_ && aliasing_->needs_reload()) {
    reload_mask_ = engine_mask();
    aliasing_->clear_reload();
  }
  const uint8_t bit = static_cast<uint8_t>(1u << index_of(engine));
  const bool due = (reload_mask_ & bit) != 0;
  reload_mask_ = static_cast<uint8_t>(reload_mask_ & ~bit);
  return due;
}

void IntelGen6Gt::rearm_directory_reload(Engine engine) {
  kernel::ScopedMutex lock(memory_);
  reload_mask_ = static_cast<uint8_t>(reload_mask_ | (1u << index_of(engine)));
}

MemStatus IntelGen6Gt::park() {
  kernel::ScopedMutex lock(life_);
  if (!gt_ || !gt_->running()) [[unlikely]] return MemStatus::NotReady;
  if (parked_) return MemStatus::Ok;
  MemStatus st = rps_.enabled() ? rps_.park() : MemStatus::Ok;
  uint32_t control = 0;
  if (st == MemStatus::Ok && !uncore_.read32(intel_mem::IntelMemRc6::kRcControl, &control)) [[unlikely]] st = MemStatus::NoWake;
  if (st == MemStatus::Ok && control == kAllOnes) [[unlikely]] st = MemStatus::Dead;
  if (st == MemStatus::Ok && control != 0 && !oa_active()) st = rc6_park(rc6_);
  if (st == MemStatus::Ok) parked_ = true;
  return st;
}

MemStatus IntelGen6Gt::unpark() {
  kernel::ScopedMutex lock(life_);
  if (!gt_ || !gt_->running()) [[unlikely]] return MemStatus::NotReady;
  if (!parked_) return MemStatus::Ok;
  uint32_t control = 0;
  MemStatus st = MemStatus::Ok;
  if (!uncore_.read32(intel_mem::IntelMemRc6::kRcControl, &control)) [[unlikely]] st = MemStatus::NoWake;
  if (st == MemStatus::Ok && control == kAllOnes) [[unlikely]] st = MemStatus::Dead;
  if (st == MemStatus::Ok && (control & kRc6ParkedControl) != 0) st = rc6_unpark(uncore_);
  if (st == MemStatus::Ok && rps_.enabled()) st = rps_.unpark();
  if (st == MemStatus::Ok) parked_ = false;
  return st;
}

bool IntelGen6Gt::parked() const {
  kernel::ScopedMutex lock(life_);
  return parked_;
}

bool IntelGen6Gt::consume_context_lost() {
  kernel::ScopedMutex lock(memory_);
  const bool lost = context_lost_;
  context_lost_ = false;
  return lost;
}

MemStatus IntelGen6Gt::bind_buffer(const driver::DmaBuffer& buffer, CacheLevel cache, bool mappable, uint64_t* address) {
  intel_mem::GgttPlacement placement;
  placement.mappable = mappable;
  kernel::ScopedMutex lock(memory_);
  return bind_locked({}, buffer.bus(), buffer.size(), cache, placement, address);
}

// The rings (uncached and in the aperture, as the PRM asks for RING_START, 5.1), the status pages and the PIPE_CONTROL scratch page (LLC:
// the CPU reads the breadcrumbs, 9.4), allocated once and bound into the current GGTT.
MemStatus IntelGen6Gt::allocate_engine_memory() {
  if (engine_memory_ready_) return MemStatus::Ok;
  allocators::IAllocator& allocator = *platform_.allocator;
  if (!pc_scratch_.valid() && !pc_scratch_.allocate(allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  MemStatus st = bind_buffer(pc_scratch_, CacheLevel::Cached, false, &pc_scratch_ggtt_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (Engine engine : kEngines) {
    if (!engine_in_use(engine)) continue;
    const uint32_t i = index_of(engine);
    if (rings_[i].valid() && rings_[i].size() != options_.ring_bytes) rings_[i].release();
    if (!rings_[i].valid() && !rings_[i].allocate(allocator, options_.ring_bytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] {
      return MemStatus::OutOfMemory;
    }
    if (!status_[i].valid() && !status_[i].allocate(allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
    EngineMemory& m = engines_mem_[i];
    st = bind_buffer(rings_[i], CacheLevel::Uncached, true, &m.ring_ggtt);
    if (st == MemStatus::Ok) st = bind_buffer(status_[i], CacheLevel::Cached, false, &m.status_ggtt);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    m.ring = rings_[i].view();
    m.status = status_[i].view();
  }
  engine_memory_ready_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6Gt::start_rings() {
  for (Engine engine : kEngines) {
    if (!engine_in_use(engine)) continue;
    EngineMemory& m = engines_mem_[index_of(engine)];
    EngineStart s;
    s.ring_size = options_.ring_bytes;
    s.ring_ggtt = m.ring_ggtt;
    s.status_page = m.status_ggtt;
    s.ppgtt = aliasing_.get() != nullptr;
    s.directory_base = directory_base();
    const MemStatus st = engines_.start(engine, s, &m.report);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    m.started = true;
  }
  rings_started_ = true;
  return MemStatus::Ok;
}

void IntelGen6Gt::stop_rings() {
  for (Engine engine : kEngines) {
    EngineMemory& m = engines_mem_[index_of(engine)];
    if (!m.started) continue;
    (void)engines_.stop(engine, &m.report);   // a ring that does not stop is in the report; the GT goes down regardless
    m.started = false;
  }
  rings_started_ = false;
}

// 7.3 steps 7 and 8: interrupts once the engines run, then RPS and the ring-frequency table (RC6 follows, last).
MemStatus IntelGen6Gt::power_up_after_engines() {
  MemStatus st = interrupts_.enable();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!rps_caps_) {
    st = rps_.read_capabilities();
    if (st != MemStatus::Ok) [[unlikely]] return st;
    st = ring_table_.read_limits();
    if (st != MemStatus::Ok) [[unlikely]] return st;
    rps_caps_ = true;
  }
  st = rps_.enable();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return ring_table_.program_ring_frequencies(options_.cpu_max_mhz);
}

// ---------------------------------------------------------------- the hooks

// Section 8: Sandy Bridge loads no firmware.
MemStatus IntelGen6Gt::load_firmware(bool) { return MemStatus::Ok; }
void IntelGen6Gt::unload_firmware() {}

MemStatus IntelGen6Gt::start_engines(bool) {
  // 7.1 step 5: every interrupt masked and cleared (the wells are held from IntelMemGt's step 3).
  MemStatus st = interrupts_.reset();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (options_.reset_at_start) {
    // 7.1 step 6 (15.7: on resume too). Step 6 of the reset clears the forcewake bookkeeping: the hold IntelMemGt keeps for the bring-up
    // is taken again, so that its release at the end stays balanced.
    st = reset_.reset(engine_mask(), &start_reset_);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (forcewake_.get(forcewake_.domains()) != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  }
  // 7.2 step 5 at start (no fence is assigned yet, so every register is cleared), 15.5 step 8 after the reset.
  st = fences_.restore();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = setup_.apply(SetupOptions{options_.keep_firmware_swizzle, options_.per_process_gtt}, &setup_report_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = allocate_engine_memory();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return start_rings();
}

MemStatus IntelGen6Gt::apply_workarounds(bool) {
  // 18 item 7: every register 7.3 wrote, read back. A register that does not hold its bits is reported (verify_mismatches()), not fatal:
  // the document gives no recovery for it.
  MemStatus st = setup_.verify(SetupOptions{options_.keep_firmware_swizzle, options_.per_process_gtt}, setup_report_, &verify_mismatches_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return power_up_after_engines();
}

MemStatus IntelGen6Gt::create_golden_contexts() {
  uint32_t cxt_size = 0;
  if (!uncore_.read32(reg::kCxtSize, &cxt_size)) [[unlikely]] return MemStatus::NoWake;
  if (cxt_size == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const uint64_t bytes = context_image_bytes(cxt_size, options_.per_process_gtt);
  if (context_.valid() && context_.size() != bytes) context_.release();
  if (!context_.valid() && !context_.allocate(*platform_.allocator, bytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] {
    return MemStatus::OutOfMemory;
  }
  // 10.5: LLC as Linux maps it on this LLC part; bound once per GGTT, so it keeps a fixed address (9.2, the A-step TLB erratum).
  return bind_buffer(context_, CacheLevel::Cached, false, &context_ggtt_);
}

void IntelGen6Gt::stop_engines() {
  if (rps_.enabled()) (void)rps_.disable();
  (void)interrupts_.reset();
  stop_rings();
}

}  // namespace hardware::intel_gen6
