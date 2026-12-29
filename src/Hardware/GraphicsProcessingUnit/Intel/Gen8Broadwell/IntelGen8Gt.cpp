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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GtSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Requests.hpp"

namespace hardware::intel_gen8 {

using intel_mem::GtStep;
using intel_mem::IntelMemCommandWriter;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kPageDwords = 1024;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kMiModeOffset = 0x9c;          // engine base + 0x9c (5.1)
constexpr uint32_t kStopRing = 1u << 8;
// The batch pages (kBatchPages).
constexpr uint32_t kEmptyPage = 0, kReadbackPage = 1, kWaPrefixPage = 2, kGoldenPage = 3;

intel_mem::IntelMemForcewake::Config forcewake_config(const intel_mem::IntelMemDevice& device) {
  intel_mem::IntelMemForcewake::Config config;
  config.device = device;
  return config;
}

intel_mem::EngineSet engine_set(Gen8EngineMask engines) {
  const Gen8EngineClasses c = gen8_engine_classes(engines);
  intel_mem::EngineSet set;
  set.render = c.render;
  set.video = c.video;
  set.video_enhance = c.video_enhance;
  set.copy = c.copy;
  return set;
}

intel_mem::ResetConfig reset_config(const Gen8DeviceInfo& device) {
  intel_mem::ResetConfig config;
  config.engines = engine_set(gen8_engines(device));
  return config;
}

[[nodiscard]] bool emit_all(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) { return w.emit(dwords); }

}  // namespace

// ---------------------------------------------------------------- construction

UniquePointer<IntelGen8Gt> IntelGen8Gt::create(const Gen8DeviceInfo& device, uint8_t revision, const Gen8GtPlatform& platform,
                                               const Gen8GtOptions& options) {
  if (!platform.registers || !platform.gtt || !platform.config || !platform.time || !platform.allocator) [[unlikely]]
    return UniquePointer<IntelGen8Gt>();
  // 5.9: HSW_EDRAM_CAP lies in the 0x120000 block, outside every forcewake range; all-ones (a device that does not answer) counts as no
  // eDRAM here and fails at the forcewake step of initialize().
  bool edram = false;
  if (device.platform == Gen8Platform::Broadwell) {
    const uint32_t cap = static_cast<uint32_t>(platform.registers->read32(hw::kHswEdramCap));
    edram = cap != kAllOnes && (cap & hw::kEdramPresent) != 0;
  }
  const intel_mem::IntelMemDevice mem = gen8_mem_device(device, revision, edram);
  UniquePointer<IntelGen8Gt> gt = UniquePointer<IntelGen8Gt>::make(*platform.allocator, device, mem, platform, options);
  if (!gt || !gt->ggtt_) [[unlikely]] return UniquePointer<IntelGen8Gt>();
  return gt;
}

intel_mem::IntelMemGtParts IntelGen8Gt::gt_parts() {
  intel_mem::IntelMemGtParts parts;
  parts.uncore = &uncore_;
  parts.ggtt = ggtt_.get();
  parts.reset = &reset_;
  // Interrupts, RC6 and RPS are this unit's own (their Gen8 forms differ from IntelMemInterrupts / IntelMemRc6 / IntelMemRps: status
  // file); the interrupt banks are set up in start_engines (step 8), RC6 and RPS after IntelMemGt (steps 11, 12).
  return parts;
}

IntelGen8Gt::IntelGen8Gt(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device, const Gen8GtPlatform& platform,
                         const Gen8GtOptions& options)
    : device_(device),
      mem_device_(mem_device),
      platform_(platform),
      options_(options),
      guest_bar_(*platform.registers),
      forcewake_(guest_bar_, *platform.time, forcewake_config(mem_device)),
      uncore_(guest_bar_, *platform.time, forcewake_, mem_device_),
      tlb_(uncore_),
      ggtt_(UniquePointer<intel_mem::IntelMemGgtt>::make(*platform.allocator, *platform.gtt, uncore_, tlb_, *platform.allocator)),
      reset_(uncore_, reset_config(device)),
      pcode_(guest_bar_, *platform.time, mem_device_),
      interrupts_(uncore_, device),
      gt_(mem_device_, gt_parts(), static_cast<intel_mem::IIntelMemGtHooks&>(*this)),
      contexts_(*platform.allocator) {
  if (device.platform == Gen8Platform::Cherryview) {
    if (platform.sideband == nullptr) own_sideband_.emplace(*platform.registers, *platform.time);
    sideband_.emplace(platform.sideband != nullptr ? *platform.sideband : own_sideband_.value());
  }
  engines_mask_ = gen8_engines(device);
}

IntelGen8Gt::~IntelGen8Gt() {
  if (running()) (void)stop();
  release_engines();
  scratch_.release();
}

MemStatus IntelGen8Gt::fail(Gen8GtFailure failure, MemStatus status) {
  failure_ = failure;
  failed_status_ = status;
  return status;
}

// ---------------------------------------------------------------- section 7

MemStatus IntelGen8Gt::initialize() {
  if (running()) [[unlikely]] return MemStatus::Busy;
  failure_ = Gen8GtFailure::None;
  failed_status_ = MemStatus::Ok;
  if (!ggtt_) [[unlikely]] return fail(Gen8GtFailure::OutOfMemory, MemStatus::OutOfMemory);
  // 17.2: a GVT-g host first, since it changes forcewake, stolen memory and the GGTT of every step below.
  MemStatus s = detect_guest();
  if (s != MemStatus::Ok) [[unlikely]] return fail(Gen8GtFailure::Guest, s);
  // Step 3: the scratch page every unused GGTT entry points at.
  if (!scratch_.allocate(*platform_.allocator, kPage, kPage, driver::DmaZone::Anywhere)) [[unlikely]]
    return fail(Gen8GtFailure::OutOfMemory, MemStatus::OutOfMemory);
  scratch_.clean();
  kernel_vm_.emplace(device_, mem_device_, *platform_.allocator);

  intel_mem::IntelMemGtConfig config;
  config.stolen.device = platform_.config;
  config.stolen.aperture_bytes = platform_.aperture_bytes;
  config.stolen.virtualized = platform_.virtualized || guest_;   // 17.2 rule 4: a guest does not use stolen memory
  intel_mem::StolenLayout unknown;   // the entry count comes from the probe at step 4 (IntelMemGt fills it in)
  config.ggtt = gen8_ggtt_config(unknown, platform_.aperture_bytes, scratch_.bus(), options_.preserve_start, options_.preserve_bytes);
  config.ggtt.mappable_bytes = platform_.aperture_bytes;
  config.engines = engine_set(engines_mask_);

  guest_failed_ = false;
  s = gt_.initialize(config);
  if (s != MemStatus::Ok) [[unlikely]] {
    release_engines();
    scratch_.release();
    return fail(guest_failed_ ? Gen8GtFailure::Guest : Gen8GtFailure::BringUp, s);
  }
  s = power_on();
  if (s != MemStatus::Ok) [[unlikely]] {
    const Gen8GtFailure failure = failure_;
    power_off();
    (void)gt_.stop();
    release_engines();
    scratch_.release();
    return fail(failure, s);
  }
  suspended_ = false;
  __atomic_store_n(&busy_, uint8_t{0}, __ATOMIC_RELEASE);
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

// Steps 11 and 12 (15.1, 15.2), after IntelMemGt released the wells (both take them themselves). A part that reports that it cannot run
// on this machine (RPS NotReady / Invalid: no frequency control; RC6 NotReady: the Broadwell power context was lost) is left off and
// the GT runs at the hardware's default; a GT that stops answering fails the bring-up.
MemStatus IntelGen8Gt::power_on() {
  rc6_on_ = rps_on_ = false;
  const uint32_t eus = topology_.eus;
  rps_.emplace(uncore_, device_, device_.platform == Gen8Platform::Broadwell ? &pcode_ : nullptr,
               sideband_.has_value() ? &sideband_.value() : nullptr, &interrupts_, eus);
  MemStatus s = rps_.value().read_limits();
  const bool limits = s == MemStatus::Ok;
  if (!limits && (s == MemStatus::Dead || s == MemStatus::NoWake || s == MemStatus::Timeout)) [[unlikely]] {
    failure_ = Gen8GtFailure::FrequencyLimits;
    return s;
  }
  const intel_mem::StolenLayout& stolen = gt_.stolen();
  Gen8Rc6Config rc6;
  rc6.stolen_base = stolen.stolen_usable ? stolen.stolen_base : 0;
  rc6.stolen_bytes = stolen.allocatable_bytes();
  rc6.cz_clock_khz = limits ? rps_.value().cz_khz() : 0;
  rc6_.emplace(uncore_, device_, rc6);
  // 17.2 rule 4: a guest never enables RC6 (the host owns the power state).
  s = guest_ ? MemStatus::NotReady : rc6_.value().enable();
  if (s == MemStatus::Ok) {
    rc6_on_ = true;
  } else if (s != MemStatus::NotReady && s != MemStatus::BadArgument) [[unlikely]] {
    failure_ = Gen8GtFailure::Rc6;
    return s;
  }
  if (limits) {
    s = rps_.value().enable();
    if (s == MemStatus::Ok) {
      rps_on_ = true;
    } else if (s != MemStatus::NotReady) [[unlikely]] {
      failure_ = Gen8GtFailure::Rps;
      return s;
    }
  }
  return MemStatus::Ok;
}

void IntelGen8Gt::power_off() {
  if (rps_.has_value()) (void)rps_.value().disable();   // best effort: the device may be why we are here
  if (rc6_.has_value()) (void)rc6_.value().disable();
  rps_on_ = rc6_on_ = false;
}

// Section 8: Gen8 runs no GuC, HuC or DMC firmware; submission goes through ELSP. This hook is the first place after step 3 set up the
// GGTT and before anything is placed in it, so a guest reserves the other guests' GGTT here (17.2 rule 3). On resume the GGTT is
// restored with its reservations.
MemStatus IntelGen8Gt::load_firmware(bool resume) {
  if (resume || !guest_) return MemStatus::Ok;
  const MemStatus s = balloon_ggtt();
  if (s != MemStatus::Ok) [[unlikely]] guest_failed_ = true;
  return s;
}

// ---------------------------------------------------------------- 17.2

MemStatus IntelGen8Gt::detect_guest() {
  guest_ = false;
  balloon_count_ = 0;
  kernel_vm_announced_ = false;
  vgpu_info_ = Gen8VgpuInfo{};
  guest_bar_.set_bare_metal();
  notifier_.reset();
  bool present = false;
  Gen8VgpuInfo info;
  const MemStatus s = gen8_detect_vgpu(*platform_.registers, &present, &info);
  // A device that reads all-ones is not a guest; step 2 reports it as dead.
  if (s == MemStatus::Dead) [[unlikely]] return MemStatus::Ok;
  if (present) vgpu_info_ = info;
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!present) return MemStatus::Ok;
  intel_mem::ForcewakeRegisters wells[IntelGen8GuestBar::kMaxWells];
  uint32_t n = 0;
  for (uint32_t d = 0; d < intel_mem::kDomainCount && n < IntelGen8GuestBar::kMaxWells; ++d)
    if (forcewake_.registers_of(static_cast<intel_mem::Domain>(d), &wells[n])) ++n;
  const MemStatus set = guest_bar_.set_guest(ArrayView<const intel_mem::ForcewakeRegisters>(wells, n));
  if (set != MemStatus::Ok) [[unlikely]] return set;
  notifier_.emplace(*platform_.registers);
  guest_ = true;
  return MemStatus::Ok;
}

// Rule 3. The GGTT already holds fixed reservations (two pages at 0, the guard page at the top, the preserved framebuffer, IntelMemGgtt)
// that may lie inside a balloon: those parts are already out of the allocator's reach, so only the rest of each balloon is reserved.
MemStatus IntelGen8Gt::balloon_ggtt() {
  balloon_count_ = 0;
  Gen8GgttRange ranges[4];
  uint32_t count = 0;
  const uint64_t space = ggtt_->address_space();
  MemStatus s = gen8_vgpu_balloons(vgpu_info_, platform_.aperture_bytes, space, ArrayView<Gen8GgttRange>(ranges), &count);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint64_t low = 2 * kPage, high = space - kPage;
  const uint64_t keep_start = options_.preserve_bytes != 0 ? options_.preserve_start & ~(kPage - 1) : 0;
  const uint64_t keep_end =
      options_.preserve_bytes != 0 ? (options_.preserve_start + options_.preserve_bytes + kPage - 1) & ~(kPage - 1) : 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t start = ranges[i].start > low ? ranges[i].start : low;
    const uint64_t end = ranges[i].end < high ? ranges[i].end : high;
    // At most two pieces: the parts before and after the preserved range when it overlaps.
    const bool overlaps = keep_end > keep_start && keep_start < end && keep_end > start;
    const Gen8GgttRange pieces[2] = {
        {start, overlaps ? (keep_start > start ? keep_start : start) : end},
        {overlaps ? (keep_end < end ? keep_end : end) : end, end},
    };
    for (const Gen8GgttRange& piece : pieces) {
      if (piece.end <= piece.start) continue;
      if ((s = ggtt_->reserve(piece.start, piece.end - piece.start)) != MemStatus::Ok) [[unlikely]] return s;
    }
    balloons_[balloon_count_++] = ranges[i];
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Gt::announce_vm(IntelGen8AddressSpace& vm, bool create) {
  if (!guest_ || !notifier_.has_value()) return MemStatus::Ok;
  uint64_t pdp[4];
  if (!vm.context_pdps(pdp)) [[unlikely]] return MemStatus::NotReady;
  // A 4-level table (Broadwell) is announced by its PML4 alone, a 3-level one (Cherryview) by its four directories.
  const ArrayView<const uint64_t> roots(pdp, vm.legacy_32bit() ? 4u : 1u);
  return notifier_.value().announce_ppgtt(create, roots);
}

void IntelGen8Gt::announce_context(const IntelGen8Context& context, bool create) {
  if (!guest_ || !notifier_.has_value() || !context.image().valid()) return;
  Gen8DescriptorRequest request;
  request.lrca = context.image().ggtt();
  request.context_id = IntelGen8ContextIdPool::context_id(0);   // any valid ID: only the lower dword is announced
  request.legacy_32bit = device_.platform == Gen8Platform::Cherryview;
  uint64_t descriptor = 0;
  if (gen8_context_descriptor(mem_device_, request, &descriptor) != MemStatus::Ok) [[unlikely]] return;
  notifier_.value().announce_context(create, descriptor & 0xFFFFFFFFull);
}

UniquePointer<IntelGen8AddressSpace> IntelGen8Gt::create_address_space() {
  if (!running()) [[unlikely]] return UniquePointer<IntelGen8AddressSpace>();
  UniquePointer<IntelGen8AddressSpace> vm = UniquePointer<IntelGen8AddressSpace>::make(*platform_.allocator, device_, mem_device_, *platform_.allocator);
  if (!vm) [[unlikely]] return vm;
  if (vm->initialize() != MemStatus::Ok || announce_vm(*vm, true) != MemStatus::Ok) [[unlikely]] return UniquePointer<IntelGen8AddressSpace>();
  return vm;
}

void IntelGen8Gt::destroy_address_space(UniquePointer<IntelGen8AddressSpace>& vm) {
  if (!vm) return;
  if (vm->ready()) (void)announce_vm(*vm, false);   // rule 6: the host lets go of the tables before they are freed
  vm = UniquePointer<IntelGen8AddressSpace>();
}

void IntelGen8Gt::unload_firmware() {}   // nothing was loaded (section 8)

// Steps 6 to 9 (and, on resume, 7 to 9).
MemStatus IntelGen8Gt::start_engines(bool resume) {
  MemStatus s;
  if (!resume) {
    s = read_topology(uncore_, device_, &topology_);   // step 6
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  s = IntelGen8GtSetup::apply(uncore_, device_, topology_.has_edram);   // step 7 (7.2's PAT and LRA ran in IntelMemGt's step 6)
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = interrupts_.setup(standalone_interrupts());   // step 8
  if (s != MemStatus::Ok) [[unlikely]] return s;
  interrupts_on_ = true;
  if (!resume) {
    if ((s = write_batches()) != MemStatus::Ok) [[unlikely]] return s;
    for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
      const Gen8Engine engine = static_cast<Gen8Engine>(i);
      if ((engines_mask_ & engine_bit(engine)) == 0) continue;
      if ((s = prepare_engine(engine)) != MemStatus::Ok) [[unlikely]] return s;
    }
    Gen8RecoveryParts parts;
    parts.reset = &reset_;
    parts.ggtt = ggtt_.get();
    parts.interrupts = &interrupts_;
    parts.rebuild = this;
    parts.edram = topology_.has_edram;
    for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
      Engine& e = engines_[i];
      if (!e.present) continue;
      parts.engines[i].execlists = &e.execlists.value();
      parts.engines[i].scheduler = &e.scheduler.value();
    }
    recovery_.emplace(uncore_, device_, parts);
  }
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if (!engines_[i].present) continue;
    if ((s = enable_engine(static_cast<Gen8Engine>(i))) != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

// Steps 9.1 and 9.2 for one engine: the status page and, on the render engine, the indirect-context workaround batch.
MemStatus IntelGen8Gt::prepare_engine(Gen8Engine engine) {
  Engine& e = slot(engine);
  MemStatus s = e.hwsp.allocate(*platform_.allocator, *ggtt_, kPage, CacheLevel::Cached);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (engine == Gen8Engine::Rcs) {
    if ((s = e.wa_batch.allocate(*platform_.allocator, *ggtt_, kPage, CacheLevel::Cached)) != MemStatus::Ok) [[unlikely]] return s;
    // The batch in the first half of the page; the Broadwell L3SQCREG4 save dword in the second (10.7).
    IntelMemCommandWriter w(e.wa_batch.dwords().first(kPageDwords / 2));
    if ((s = IntelGen8IndirectCtx::build(w, device_.platform, static_cast<uint32_t>(e.wa_batch.ggtt() + kPage / 2))) != MemStatus::Ok) [[unlikely]]
      return s;
    e.wa_bytes = static_cast<uint32_t>(w.count() * 4);
    e.wa_batch.clean();
  }
  e.execlists.emplace(uncore_, gen8_execlist_config(engine, e.hwsp.dwords(), e.hwsp.ggtt()));
  e.scheduler.emplace(e.execlists.value(), device_, mem_device_, engine, static_cast<uint32_t>(e.hwsp.ggtt()));
  e.golden.emplace(*platform_.allocator);
  e.present = true;
  return MemStatus::Ok;
}

// Step 9.3 (10.2), also on resume and after the engine was reset for an ESR error.
MemStatus IntelGen8Gt::enable_engine(Gen8Engine engine) {
  Engine& e = slot(engine);
  // 10.8 step 6: the busy-wait word must read 0 whenever the status page is (re)initialised.
  e.hwsp.dwords()[hw::kHwspPreemptOffset / 4] = 0;
  e.hwsp.clean();
  Gen8EngineEnable enable;
  const MemStatus s = gen8_enable_execlists(e.execlists.value(), uncore_, engine, &enable);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  e.needs_reset = enable.needs_reset;
  return MemStatus::Ok;
}

// Gen8 has no GT, engine or whitelist workaround entries beyond 16.2's (applied with step 7 in start_engines, before the engines, as
// section 7 orders them) and 16.1's (in the first request of the default image). What runs at this place is section 7's failure check
// of step 9.3: an engine whose RING_ESR was not 0 after the enable carries an error from before and is reset, then enabled again.
MemStatus IntelGen8Gt::apply_workarounds(bool) {
  Gen8EngineMask carrying = 0;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i)
    if (engines_[i].present && engines_[i].needs_reset) carrying = static_cast<Gen8EngineMask>(carrying | (1u << i));
  if (carrying == 0) return MemStatus::Ok;
  MemStatus s = reset_.reset_engines(engine_set(carrying));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((carrying & (1u << i)) == 0) continue;
    if ((s = enable_engine(static_cast<Gen8Engine>(i))) != MemStatus::Ok) [[unlikely]] return s;
    if (engines_[i].needs_reset) [[unlikely]] return MemStatus::Invalid;   // still an error after the reset: the engine is not usable
    engines_[i].reset_at_start = true;
  }
  return MemStatus::Ok;
}

// The undo of step 9 (also before suspend): interrupts off, every engine's ring stopped (MI_MODE STOP_RING, 15.4 step 1's wait).
void IntelGen8Gt::stop_engines() {
  if (interrupts_on_) (void)interrupts_.teardown(standalone_interrupts());
  interrupts_on_ = false;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if (!engines_[i].present) continue;
    const Gen8Engine engine = static_cast<Gen8Engine>(i);
    bool timed_out = false, by_head = false;
    if (recovery_.has_value()) {
      (void)recovery_.value().stop_engine(engine, &timed_out, &by_head);
    } else {
      (void)uncore_.masked_set(gen8_engine_info(engine).base + kMiModeOffset, static_cast<uint16_t>(kStopRing));
    }
  }
}

void IntelGen8Gt::release_engines() {
  recovery_.reset();
  for (Engine& e : engines_) {
    if (e.kernel) {
      forget_context(e.kernel.get());
      announce_context(*e.kernel, false);
      e.kernel = UniquePointer<IntelGen8Context>();
    }
    if (e.scheduler.has_value()) e.scheduler.value().forget_all();
    e.scheduler.reset();
    e.execlists.reset();
    e.golden.reset();
    e.hwsp.release();
    e.wa_batch.release();
    e.wa_bytes = 0;
    e.present = e.needs_reset = e.reset_at_start = false;
  }
  batches_.release();
  if (kernel_vm_announced_ && kernel_vm_.has_value()) (void)announce_vm(kernel_vm_.value(), false);
  kernel_vm_announced_ = false;
  kernel_vm_.reset();
  rps_.reset();
  rc6_.reset();
}

// The four batch pages: an empty batch, the 16.1 read-back, the 16.1 load chained into the golden state, the golden state.
MemStatus IntelGen8Gt::write_batches() {
  MemStatus s = batches_.allocate(*platform_.allocator, *ggtt_, kBatchPages * kPage, CacheLevel::Cached);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  ArrayView<uint32_t> all = batches_.dwords();

  IntelMemCommandWriter empty(all.subview(kEmptyPage * kPageDwords, kPageDwords));
  if (!empty.emit(hw::kMiBatchBufferEnd) || !empty.emit(hw::kMiNoop)) [[unlikely]] return MemStatus::NoSpace;

  // 16.1 "read each register back after the first context has run (through MI_STORE_REGISTER_MEM in that context)".
  Gen8RegisterValue list[kMaxContextWorkarounds];
  const uint32_t count = device_.platform == Gen8Platform::Broadwell || device_.platform == Gen8Platform::Cherryview
                             ? IntelGen8ContextWorkarounds::list(device_, list)
                             : 0;
  IntelMemCommandWriter readback(all.subview(kReadbackPage * kPageDwords, kReadbackOffset / 4));
  const uint64_t results = batch_ggtt(kReadbackPage) + kReadbackOffset;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t srm[4] = {hw::kMiStoreRegisterMem | hw::kMiGgtt, list[i].offset, static_cast<uint32_t>(results + 4u * i), 0};
    if (!emit_all(readback, ArrayView<const uint32_t>(srm))) [[unlikely]] return MemStatus::NoSpace;
  }
  if (!readback.emit(hw::kMiBatchBufferEnd) || !readback.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;

  // GoldenState "Rules for using it": the copy, the four base addresses relocated to the batch's own GGTT address, MI_NOOP to 64 bytes
  // (944 dwords already are), one more MI_BATCH_BUFFER_END that is not executed.
  const uint64_t golden_ggtt = batch_ggtt(kGoldenPage);
  ArrayView<uint32_t> golden = all.subview(kGoldenPage * kPageDwords, kPageDwords);
  IntelMemCommandWriter gw(golden);
  if (!gw.emit(ArrayView<const uint32_t>(golden::kBatch)) || !gw.pad_to(16) || !gw.emit(hw::kMiBatchBufferEnd)) [[unlikely]]
    return MemStatus::NoSpace;
  for (uint32_t offset : golden::kRelocationOffsets) {
    const uint32_t index = offset / 4;
    const uint64_t sum = uint64_t{golden[index]} + golden_ggtt;
    golden[index] = static_cast<uint32_t>(sum);
    golden[index + 1] += static_cast<uint32_t>(sum >> 32);
  }

  // The render engine's first request: 16.1 (barrier, one LRI, MI_NOOP, barrier), then a chained (first-level) start of the golden state,
  // both privileged from the GGTT (11.2: "both in privileged mode").
  IntelMemCommandWriter prefix(all.subview(kWaPrefixPage * kPageDwords, kPageDwords));
  if ((s = IntelGen8ContextWorkarounds::emit(prefix, device_)) != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t start[3] = {hw::kMiBatchBufferStart, static_cast<uint32_t>(golden_ggtt), static_cast<uint32_t>(golden_ggtt >> 32)};
  if (!emit_all(prefix, ArrayView<const uint32_t>(start)) || !prefix.emit(hw::kMiNoop)) [[unlikely]] return MemStatus::NoSpace;
  batches_.clean();
  return MemStatus::Ok;
}

// Step 10 for every engine, then the kernel contexts from the default images and the 16.1 read-back.
MemStatus IntelGen8Gt::create_golden_contexts() {
  MemStatus s = kernel_vm_.value().initialize();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = announce_vm(kernel_vm_.value(), true)) != MemStatus::Ok) [[unlikely]] return s;
  kernel_vm_announced_ = guest_;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if (!engines_[i].present) continue;
    if ((s = record_default_image(static_cast<Gen8Engine>(i))) != MemStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if (!engines_[i].present) continue;
    if ((s = start_kernel_context(static_cast<Gen8Engine>(i))) != MemStatus::Ok) [[unlikely]] return s;
  }
  return check_context_workarounds();
}

MemStatus IntelGen8Gt::record_default_image(Gen8Engine engine) {
  Engine& e = slot(engine);
  const bool render = engine == Gen8Engine::Rcs;
  Gen8ContextConfig config;
  config.engine = engine;
  config.ring_bytes = options_.kernel_ring_bytes;
  config.vm = &kernel_vm_.value();
  config.wa_batch_ggtt = render ? e.wa_batch.ggtt() : 0;
  config.wa_batch_bytes = render ? e.wa_bytes : 0;
  IntelGen8Context first(device_, mem_device_), second(device_, mem_device_);
  // 17.2 rule 6: both contexts are announced while they exist (the destroy messages go before their memory, on every path).
  struct Announced {
    IntelGen8Gt& gt;
    IntelGen8Context& context;
    bool sent = false;
    ~Announced() {
      if (sent) gt.announce_context(context, false);
    }
  } announced_first{*this, first}, announced_second{*this, second};
  MemStatus s = first.build(*platform_.allocator, *ggtt_, config, ConstByteView());
  if (s != MemStatus::Ok) [[unlikely]] return s;
  announce_context(first, true);
  announced_first.sent = true;
  if ((s = second.build(*platform_.allocator, *ggtt_, config, ConstByteView())) != MemStatus::Ok) [[unlikely]] return s;
  announce_context(second, true);
  announced_second.sent = true;

  IntelGen8Scheduler& scheduler = e.scheduler.value();
  Gen8Fence a, b;
  const uint64_t timeout = options_.default_context_timeout_us;
  s = scheduler.submit(first.sched(), {batch_ggtt(render ? kWaPrefixPage : kEmptyPage), false}, &a);
  if (s == MemStatus::Ok) s = wait(engine, a, timeout);
  // The second context switches the first out, so that the hardware saves it.
  if (s == MemStatus::Ok) s = scheduler.submit(second.sched(), {batch_ggtt(kEmptyPage), false}, &b);
  if (s == MemStatus::Ok) s = wait(engine, b, timeout);
  if (s == MemStatus::Ok) s = wait_engine_idle(engine, timeout);
  if (s != MemStatus::Ok) [[unlikely]] {
    scheduler.forget_all();   // the contexts are freed below: the scheduler must not keep them
    return s;
  }
  first.image().invalidate();
  return e.golden.value().capture(first.image_writer().logical());
}

MemStatus IntelGen8Gt::start_kernel_context(Gen8Engine engine) {
  Engine& e = slot(engine);
  e.kernel = create_context(engine, nullptr, options_.kernel_ring_bytes);
  if (!e.kernel) [[unlikely]] return MemStatus::OutOfMemory;
  // Its first request proves that a context built from the default image restores (render: it also stores the 16.1 registers).
  return run_kernel_request(engine, batch_ggtt(engine == Gen8Engine::Rcs ? kReadbackPage : kEmptyPage));
}

MemStatus IntelGen8Gt::run_kernel_request(Gen8Engine engine, uint64_t batch) {
  Engine& e = slot(engine);
  Gen8Fence fence;
  MemStatus s = e.scheduler.value().submit(e.kernel->sched(), {batch, false}, &fence);
  if (s == MemStatus::Ok) s = wait(engine, fence, options_.default_context_timeout_us);
  if (s == MemStatus::Ok) s = wait_engine_idle(engine, options_.default_context_timeout_us);
  return s;
}

MemStatus IntelGen8Gt::check_context_workarounds() {
  if (!slot(Gen8Engine::Rcs).present) return MemStatus::Ok;
  Gen8RegisterValue list[kMaxContextWorkarounds];
  const uint32_t count = IntelGen8ContextWorkarounds::list(device_, list);
  batches_.invalidate();
  ArrayView<const uint32_t> results = batches_.dwords().subview(kReadbackPage * kPageDwords + kReadbackOffset / 4, kMaxContextWorkarounds);
  for (uint32_t i = 0; i < count; ++i)
    if (!IntelGen8ContextWorkarounds::verify(device_, list[i].offset, results[i])) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- contexts

bool IntelGen8Gt::register_context(IntelGen8Context* context) {
  kernel::ScopedMutex lock(contexts_mutex_);
  return contexts_.push_back(context);
}

void IntelGen8Gt::forget_context(IntelGen8Context* context) {
  kernel::ScopedMutex lock(contexts_mutex_);
  for (uint64_t i = 0; i < contexts_.count(); ++i) {
    if (contexts_[i] != context) continue;
    (void)contexts_.remove_at(i);
    return;
  }
}

UniquePointer<IntelGen8Context> IntelGen8Gt::create_context(Gen8Engine engine, IntelGen8AddressSpace* vm, uint32_t ring_bytes) {
  if (engine >= Gen8Engine::Count || !slot(engine).present || !kernel_vm_.has_value()) [[unlikely]] return UniquePointer<IntelGen8Context>();
  Engine& e = slot(engine);
  if (!e.golden.value().valid()) [[unlikely]] return UniquePointer<IntelGen8Context>();
  UniquePointer<IntelGen8Context> context = UniquePointer<IntelGen8Context>::make(*platform_.allocator, device_, mem_device_);
  if (!context) [[unlikely]] return context;
  Gen8ContextConfig config;
  config.engine = engine;
  config.ring_bytes = ring_bytes;
  config.vm = vm != nullptr ? vm : &kernel_vm_.value();
  if (engine == Gen8Engine::Rcs) {
    config.wa_batch_ggtt = e.wa_batch.ggtt();
    config.wa_batch_bytes = e.wa_bytes;
  }
  if (context->build(*platform_.allocator, *ggtt_, config, e.golden.value().bytes()) != MemStatus::Ok || !register_context(context.get()))
      [[unlikely]]
    return UniquePointer<IntelGen8Context>();
  // 17.1 step 3: a render context made during an OA session carries the session's values too.
  if (oa_.has_value() && engine == Gen8Engine::Rcs && oa_write_image(*context, oa_context_control_, oa_flex_) != MemStatus::Ok) [[unlikely]] {
    forget_context(context.get());
    return UniquePointer<IntelGen8Context>();
  }
  announce_context(*context, true);
  return context;
}

// The scheduler keeps a pointer to a context while it is on the hardware or has requests queued, so the memory may go only once the
// engine is done with it: the engine is drained (bounded by the default-context timeout); one that does not drain is reset (15.4),
// which cancels its requests; if it is still referenced after that, the engine was stopped by the reset and the scheduler forgets it.
void IntelGen8Gt::destroy_context(UniquePointer<IntelGen8Context>& context) {
  if (!context) return;
  forget_context(context.get());
  if (context->ready() && running()) {
    const Gen8Engine engine = context->engine();
    Engine& e = slot(engine);
    if (e.present && e.scheduler.has_value()) {
      MemStatus s = suspended_ ? MemStatus::NotReady : wait_engine_idle(engine, options_.default_context_timeout_us);
      if (s != MemStatus::Ok && !suspended_ && recovery_.has_value()) [[unlikely]] {
        (void)reset_engines(engine_bit(engine));
        s = wait_engine_idle(engine, options_.default_context_timeout_us);
      }
      if (s != MemStatus::Ok || context->sched().on_hardware()) [[unlikely]] e.scheduler.value().forget_all();
    }
  }
  announce_context(*context, false);
  context = UniquePointer<IntelGen8Context>();
}

MemStatus IntelGen8Gt::rebuild(Gen8SchedContext& context) {
  IntelGen8Context* owner = nullptr;
  {
    kernel::ScopedMutex lock(contexts_mutex_);
    for (IntelGen8Context* c : contexts_)
      if (c->ready() && &c->sched() == &context) owner = c;
  }
  if (owner == nullptr) [[unlikely]] return MemStatus::BadArgument;
  return owner->rebuild(default_image(owner->engine()));
}

// ---------------------------------------------------------------- submission and interrupts

void IntelGen8Gt::note_busy() {
  if (__atomic_exchange_n(&busy_, uint8_t{1}, __ATOMIC_ACQ_REL) != 0) return;
  // 15.1: Broadwell leaves the RC6 it requested on idle; 15.2: the frequency before idle back.
  if (rc6_on_) (void)rc6_.value().gt_busy();
  if (rps_on_) (void)rps_.value().busy();
}

void IntelGen8Gt::note_idle_if_done() {
  for (const Engine& e : engines_)
    if (e.present && e.scheduler.value().queued_requests() != 0) return;
  if (__atomic_exchange_n(&busy_, uint8_t{0}, __ATOMIC_ACQ_REL) == 0) return;
  // 15.2: the minimum before RC6 is entered; 15.1: the Broadwell software entry with the RC6_CTX_INFO check.
  if (rps_on_) (void)rps_.value().idle();
  if (rc6_on_) (void)rc6_.value().gt_idle();
}

MemStatus IntelGen8Gt::submit(IntelGen8Context& context, const Gen8Submission& submission, Gen8Fence* fence) {
  if (!running() || suspended_ || !context.ready()) [[unlikely]] return MemStatus::NotReady;
  Engine& e = slot(context.engine());
  if (!e.present) [[unlikely]] return MemStatus::BadArgument;
  {
    kernel::ScopedMutex lock(service_mutex_);
    note_busy();
  }
  return e.scheduler.value().submit(context.sched(), submission, fence);
}

bool IntelGen8Gt::fast_interrupt() { return interrupts_.handle(); }

MemStatus IntelGen8Gt::set_standalone_interrupts(bool standalone) {
  kernel::ScopedMutex lock(service_mutex_);
  if (standalone_interrupts() == standalone) return MemStatus::Ok;
  if (interrupts_on_) {
    const MemStatus s = interrupts_.hand_over_master(standalone);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  __atomic_store_n(&options_.standalone_interrupts, standalone, __ATOMIC_RELEASE);
  return MemStatus::Ok;
}

MemStatus IntelGen8Gt::service(bool poll) {
  kernel::ScopedMutex lock(service_mutex_);
  return service_locked(poll);
}

MemStatus IntelGen8Gt::reset_engines(Gen8EngineMask engines) {
  if (!recovery_.has_value()) [[unlikely]] return MemStatus::NotReady;
  kernel::ScopedMutex lock(service_mutex_);
  Gen8ResetReport report;
  const MemStatus s = recovery_.value().reset(engines, false, &report);
  note_idle_if_done();
  return s;
}

MemStatus IntelGen8Gt::service_locked(bool poll) {
  Gen8InterruptWork work;
  MemStatus first = poll ? interrupts_.poll(standalone_interrupts(), &work) : interrupts_.take_work(&work);
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    Engine& e = engines_[i];
    if (!e.present) continue;
    // A poll looks at every engine's CSB: an event may have been seen by a routine whose work was taken elsewhere.
    const bool switched = (work.events[i] & (hw::kEngineContextSwitch | hw::kEngineUser)) != 0;
    if (!poll && !switched) continue;
    const MemStatus s = e.scheduler.value().process_interrupt();
    if (s != MemStatus::Ok && first == MemStatus::Ok) [[unlikely]] first = s;
  }
  if (work.reset != 0 && recovery_.has_value() && running()) {
    // 14.4 step 3 / 15.4: a command streamer error: EMR is all-ones now; the engines are reset and their contexts recovered.
    Gen8ResetReport report;
    const MemStatus s = recovery_.value().reset(static_cast<Gen8EngineMask>(work.reset & engines_mask_), false, &report);
    if (s != MemStatus::Ok && first == MemStatus::Ok) [[unlikely]] first = s;
  }
  if (work.pm_events != 0) {
    if (rps_on_) {
      const MemStatus s = rps_.value().on_events(work.pm_events);   // hands the events back to bank 2 itself
      if (s != MemStatus::Ok && first == MemStatus::Ok) [[unlikely]] first = s;
    } else {
      interrupts_.pm_events_done();
    }
  }
  note_idle_if_done();
  return first;
}

MemStatus IntelGen8Gt::wait(Gen8Engine engine, const Gen8Fence& fence, uint64_t timeout_us) {
  if (engine >= Gen8Engine::Count || !slot(engine).present || fence.context == nullptr) [[unlikely]] return MemStatus::BadArgument;
  driver::ITimeSource& time = *platform_.time;
  const uint64_t start = time.now_us();
  for (;;) {
    const MemStatus s = service(true);
    if (s == MemStatus::Dead) [[unlikely]] return s;
    if (IntelGen8Scheduler::fence_signalled(fence)) return slot(engine).scheduler.value().fence_failed(fence) ? MemStatus::Invalid : MemStatus::Ok;
    if (time.now_us() - start >= timeout_us) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(kPollUs);
  }
}

// Until the engine has nothing queued and no context on the hardware (the last one saved on its switch to idle).
MemStatus IntelGen8Gt::wait_engine_idle(Gen8Engine engine, uint64_t timeout_us) {
  Engine& e = slot(engine);
  driver::ITimeSource& time = *platform_.time;
  const uint64_t start = time.now_us();
  for (;;) {
    const MemStatus s = service(true);
    if (s == MemStatus::Dead) [[unlikely]] return s;
    const IntelGen8Scheduler& scheduler = e.scheduler.value();
    if (scheduler.queued_requests() == 0 && scheduler.tags_in_use() == 0 && !e.execlists.value().pending()) return MemStatus::Ok;
    if (time.now_us() - start >= timeout_us) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(kPollUs);
  }
}

MemStatus IntelGen8Gt::wait_idle(uint64_t timeout_us) {
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if (!engines_[i].present) continue;
    const MemStatus s = wait_engine_idle(static_cast<Gen8Engine>(i), timeout_us);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Gt::heartbeat(Gen8EngineMask* hung) {
  *hung = 0;
  if (!running() || suspended_ || !recovery_.has_value()) [[unlikely]] return MemStatus::NotReady;
  kernel::ScopedMutex lock(service_mutex_);
  (void)service_locked(true);
  MemStatus s = recovery_.value().check_all(hung);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (*hung == 0) return MemStatus::Ok;
  Gen8ResetReport report;
  s = recovery_.value().reset(*hung, false, &report);
  note_idle_if_done();
  return s;
}

// ---------------------------------------------------------------- stop, suspend, resume

MemStatus IntelGen8Gt::stop() {
  if (!running()) [[unlikely]] return MemStatus::NotReady;
  if (oa_.has_value()) (void)close_oa();
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  power_off();
  MemStatus s = MemStatus::Ok;
  if (gt_.running()) s = gt_.stop();
  else if (interrupts_on_) stop_engines();   // suspended: IntelMemGt already took it down
  release_engines();
  scratch_.release();
  suspended_ = false;
  return s;
}

MemStatus IntelGen8Gt::suspend() {
  if (!running() || suspended_) [[unlikely]] return MemStatus::NotReady;
  if (oa_.has_value()) [[unlikely]] return MemStatus::Busy;   // the OA session holds forcewake and keeps RC6 off: close it first
  // 15.3: the engines idle, each switched to its kernel context so that the user contexts' images are saved.
  MemStatus s = wait_idle(options_.default_context_timeout_us);
  for (uint32_t i = 0; s == MemStatus::Ok && i < kGen8EngineCount; ++i) {
    if (!engines_[i].present || !engines_[i].kernel) continue;
    s = run_kernel_request(static_cast<Gen8Engine>(i), batch_ggtt(kEmptyPage));
  }
  if (s != MemStatus::Ok) [[unlikely]] return s;
  power_off();   // RPS interrupts and RC6 off
  suspended_ = true;
  return gt_.suspend();   // interrupts masked and reset, engines stopped, wells released and the requests cleared
}

MemStatus IntelGen8Gt::resume() {
  if (!running() || !suspended_) [[unlikely]] return MemStatus::NotReady;
  // 15.3: forcewake reset, the GGTT rewritten from its shadow, PAT, the reset, step 7, the interrupt banks, execlists enabled.
  MemStatus s = gt_.resume();
  if (s != MemStatus::Ok) [[unlikely]] {
    __atomic_store_n(&running_, false, __ATOMIC_RELEASE);   // IntelMemGt left everything off; the memory goes too
    release_engines();
    scratch_.release();
    suspended_ = false;
    return fail(Gen8GtFailure::BringUp, s);
  }
  suspended_ = false;
  {
    // Context images survived in memory; each is restored by force on its first submission (15.3).
    kernel::ScopedMutex lock(contexts_mutex_);
    for (IntelGen8Context* c : contexts_)
      if (c->ready()) c->sched().mark_image_modified();
  }
  s = power_on();
  if (s != MemStatus::Ok) [[unlikely]] {
    const Gen8GtFailure failure = failure_;
    __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
    power_off();
    (void)gt_.stop();
    release_engines();
    scratch_.release();
    return fail(failure, s);
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- 17.1 OA

MemStatus IntelGen8Gt::oa_write_image(IntelGen8Context& context, uint32_t context_control, const uint32_t (&flex)[7]) {
  if (!context.ready() || context.engine() != Gen8Engine::Rcs) return MemStatus::Ok;
  const MemStatus s = gen8_oa_write_context_image(context.image().dwords().subview(kPageDwords, kPageDwords), context_control, flex);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  context.image().clean();
  context.sched().mark_image_modified();   // restored in full on its next submission, so the hardware loads the new values
  return MemStatus::Ok;
}

// Step 3 (and step 4 when `writes` is not empty). The render engine is drained first, so no context is on the hardware while its
// image is written; then the render engine's kernel context runs one batch: the per-context registers and the set's writes.
MemStatus IntelGen8Gt::oa_configure_contexts(uint32_t context_control, const uint32_t (&flex)[7], ArrayView<const oa::RegisterWrite> writes) {
  MemStatus s = wait_engine_idle(Gen8Engine::Rcs, options_.default_context_timeout_us);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  {
    kernel::ScopedMutex lock(contexts_mutex_);
    for (IntelGen8Context* c : contexts_)
      if ((s = oa_write_image(*c, context_control, flex)) != MemStatus::Ok) [[unlikely]] return s;
  }
  IntelMemCommandWriter w(oa_batch_.dwords());
  if ((s = gen8_oa_emit_context_registers(w, context_control, flex)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_oa_emit_writes(w, writes)) != MemStatus::Ok) [[unlikely]] return s;
  if (!w.emit(hw::kMiBatchBufferEnd) || !w.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  oa_batch_.clean();
  return run_kernel_request(Gen8Engine::Rcs, oa_batch_.ggtt());
}

void IntelGen8Gt::oa_end_session() {
  oa_buffer_.release();
  oa_batch_.release();
  if (oa_rc6_was_on_ && rc6_.has_value()) {
    kernel::ScopedMutex lock(service_mutex_);
    rc6_on_ = rc6_.value().enable() == MemStatus::Ok;
  }
  oa_rc6_was_on_ = false;
  if (oa_forcewake_held_) forcewake_.put(forcewake_.domains());
  oa_forcewake_held_ = false;
  oa_context_control_ = 0;
  for (uint32_t& v : oa_flex_) v = 0;
  oa_.reset();
}

MemStatus IntelGen8Gt::open_oa(const Gen8OaOptions& options) {
  if (!running() || suspended_ || !slot(Gen8Engine::Rcs).present || !slot(Gen8Engine::Rcs).kernel) [[unlikely]] return MemStatus::NotReady;
  if (oa_.has_value()) [[unlikely]] return MemStatus::Busy;
  uint32_t code = 0;
  if (options.set == nullptr || options.set->cherryview != (device_.platform == Gen8Platform::Cherryview) ||
      gen8_oa_report_bytes(options.format) == 0 || options.exponent > kOaMaxExponent || !gen8_oa_size_code(options.buffer_bytes, &code))
      [[unlikely]]
    return MemStatus::BadArgument;
  // The set's writes for this GT's slices and subslices.
  const Gen8OaMasks masks = gen8_oa_masks(topology_);
  uint32_t count = 0;
  (void)gen8_oa_set_writes(*options.set, masks, ArrayView<oa::RegisterWrite>(), &count);   // NoSpace: only the count
  List<oa::RegisterWrite> writes(*platform_.allocator);
  if (!writes.resize(count)) [[unlikely]] return MemStatus::OutOfMemory;
  MemStatus s = gen8_oa_set_writes(*options.set, masks, writes.view(), &count);
  if (s != MemStatus::Ok) [[unlikely]] return s;

  oa_.emplace(uncore_, *platform_.time);
  // Step 1: forcewake for the whole session (a guest has none, 17.2), and no RC6 (the mux state is not in the power context).
  if (!guest_) {
    if (forcewake_.get(forcewake_.domains()) != intel_mem::ForcewakeStatus::Ok) [[unlikely]] {
      oa_end_session();
      return MemStatus::NoWake;
    }
    oa_forcewake_held_ = true;
  }
  if (rc6_on_) {
    {
      kernel::ScopedMutex lock(service_mutex_);
      oa_rc6_was_on_ = true;
      rc6_on_ = false;
      s = rc6_.value().disable();
    }
    if (s != MemStatus::Ok) [[unlikely]] {
      oa_end_session();
      return s;
    }
  }
  // Step 2: the buffer, aligned to its size in the GGTT, write-back (Broadwell: LLC coherent).
  intel_mem::GgttPlacement placement;
  placement.alignment = options.buffer_bytes;
  s = oa_buffer_.allocate(*platform_.allocator, *ggtt_, options.buffer_bytes, CacheLevel::Cached, placement);
  // The batch: the per-context LRI (17 dwords), the set in LRIs of up to kOaLriPairs, the end.
  const uint64_t batch_dwords = 17 + 2 * uint64_t{count} + (count + kOaLriPairs - 1) / kOaLriPairs + 2;
  if (s == MemStatus::Ok) s = oa_batch_.allocate(*platform_.allocator, *ggtt_, batch_dwords * 4, CacheLevel::Cached);
  if (s != MemStatus::Ok) [[unlikely]] {
    oa_end_session();
    return s;
  }
  // Steps 3 and 4, then the settle delay.
  oa_context_control_ = gen8_oa_context_control(options.exponent, options.timer);
  gen8_oa_flex_values(*options.set, oa_flex_);
  s = oa_configure_contexts(oa_context_control_, oa_flex_, writes.view());
  if (s == MemStatus::Ok) {
    platform_.time->delay_us(kOaMuxSettleUs);
    // Steps 5 and 6.
    Gen8OaBufferPlacement buffer;
    buffer.ggtt = oa_buffer_.ggtt();
    buffer.cpu = oa_buffer_.view();
    s = oa_.value().start(buffer, options.format);
    oa_buffer_.clean();
  }
  if (s != MemStatus::Ok) [[unlikely]] {
    // Back to no session: the context values cleared again, NOA off.
    const uint32_t zero[7] = {};
    (void)oa_configure_contexts(0, zero, ArrayView<const oa::RegisterWrite>());
    (void)oa_.value().disable_noa();
    oa_end_session();
    return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Gt::read_oa(ByteView out, Gen8OaReadResult* result) {
  if (result == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if (!oa_.has_value()) [[unlikely]] return MemStatus::NotReady;
  oa_buffer_.invalidate();   // what the GPU wrote (Cherryview has no LLC)
  const MemStatus s = oa_.value().read(out, result);
  oa_buffer_.clean();        // the consumed reports' zeroed ID and timestamp dwords
  return s;
}

MemStatus IntelGen8Gt::close_oa() {
  if (!oa_.has_value()) return MemStatus::Ok;
  MemStatus first = oa_.value().stop();
  if (running() && !suspended_) {
    const uint32_t zero[7] = {};
    const MemStatus s = oa_configure_contexts(0, zero, ArrayView<const oa::RegisterWrite>());
    if (s != MemStatus::Ok && first == MemStatus::Ok) [[unlikely]] first = s;
  }
  const MemStatus s = oa_.value().disable_noa();
  if (s != MemStatus::Ok && first == MemStatus::Ok) [[unlikely]] first = s;
  oa_end_session();
  return first;
}

bool IntelGen8Gt::engine_reset_at_start(Gen8Engine engine) const {
  return engine < Gen8Engine::Count && engines_[static_cast<uint32_t>(engine)].reset_at_start;
}

ConstByteView IntelGen8Gt::default_image(Gen8Engine engine) const {
  if (engine >= Gen8Engine::Count) [[unlikely]] return ConstByteView();
  const Engine& e = engines_[static_cast<uint32_t>(engine)];
  return e.golden.has_value() ? e.golden.value().bytes() : ConstByteView();
}

IntelGen8Context* IntelGen8Gt::kernel_context(Gen8Engine engine) {
  return engine < Gen8Engine::Count ? slot(engine).kernel.get() : nullptr;
}

IntelGen8Scheduler* IntelGen8Gt::scheduler(Gen8Engine engine) {
  if (engine >= Gen8Engine::Count || !slot(engine).scheduler.has_value()) [[unlikely]] return nullptr;
  return &slot(engine).scheduler.value();
}

uint64_t IntelGen8Gt::engine_status_page(Gen8Engine engine) const {
  return engine < Gen8Engine::Count ? engines_[static_cast<uint32_t>(engine)].hwsp.ggtt() : 0;
}

MemStatus IntelGen8Gt::i915_facts(uint64_t system_memory_bytes, uint64_t system_memory_free, intel_mem::I915DeviceFacts* out) const {
  if (!running()) [[unlikely]] return MemStatus::NotReady;
  Gen8I915Inputs inputs;
  inputs.revision = mem_device_.revision;
  inputs.engines_started = engines_mask_;
  inputs.system_memory_bytes = system_memory_bytes;
  inputs.system_memory_free = system_memory_free;
  const intel_mem::StolenLayout& layout = gt_.stolen();
  inputs.stolen_bytes = layout.stolen_usable ? layout.stolen_bytes : 0;
  return make_gen8_i915_facts(device_, topology_, inputs, out);
}

}  // namespace hardware::intel_gen8
