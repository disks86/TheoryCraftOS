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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;
namespace cmd = intel_mem::cmd;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint64_t kDmaLimit39 = uint64_t{1} << 39;
constexpr uint32_t kMinRing = 4096, kMaxRing = 2u * 1024u * 1024u;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// The ordering 10.4 step 2 asks for: the image and ring writes are globally visible before the MMIO write that starts the hardware.
inline void store_fence() {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_sfence();
#endif
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

}  // namespace

// ---------------------------------------------------------------- IDs

bool IclContextIds::allocate(uint32_t* id) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t w = 0; w < kWords; ++w) {
    const uint64_t free = ~used_[w];
    if (free == 0) continue;
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(free));
    used_[w] |= uint64_t{1} << bit;
    ++count_;
    *id = w * 64 + bit;
    return true;
  }
  return false;
}

bool IclContextIds::release(uint32_t id) {
  if (id == 0 || id > kLast) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  const uint64_t bit = uint64_t{1} << (id % 64);
  if ((used_[id / 64] & bit) == 0) [[unlikely]] return false;
  used_[id / 64] &= ~bit;
  --count_;
  return true;
}

bool IclContextIds::in_use(uint32_t id) const {
  if (id == 0 || id > kLast) return false;
  kernel::ScopedMutex lock(mutex_);
  return (used_[id / 64] >> (id % 64)) & 1u;
}

uint32_t IclContextIds::count() const {
  kernel::ScopedMutex lock(mutex_);
  return count_;
}

MemStatus context_descriptor(const IclDevice& device, IclEngine engine, uint64_t context_ggtt, uint32_t software_id, bool force_restore,
                             uint64_t* descriptor) {
  if (software_id == 0 || software_id > IclContextIds::kLast) [[unlikely]] return MemStatus::BadArgument;
  const IclEngineInfo& info = engine_info(engine);
  intel_mem::DescriptorFields f;
  f.context = context_ggtt;
  f.software_id = software_id;
  f.engine_class = info.engine_class;
  f.engine_instance = info.instance;
  f.legacy_32bit = false;   // mode 3: 4-level tables
  f.privileged = true;
  f.force_restore = force_restore;
  return intel_mem::encode_descriptor(device.mem, f, descriptor);
}

// ---------------------------------------------------------------- context images

MemStatus render_context_fits(intel_mem::IntelMemUncore& uncore, uint32_t* lines) {
  uint32_t value = 0;
  if (!uncore.read32(kCxtSize, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const uint32_t n = kCxtSizeRender.take(value);
  *lines = n;
  if (n == 0) [[unlikely]] return MemStatus::Invalid;   // no size reported: the field has no meaning for 0
  // The status page and the register-state page come first; the engine state follows (10.2: a reading of "excluding the ring context").
  const uint64_t needed = 2u * 4096u + uint64_t{n} * kCacheLine;
  if (needed > IntelIclContext::image_bytes(IclEngine::Rcs0)) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

MemStatus IntelIclContext::check(const IclContextSetup& s) const {
  const uint32_t bytes = image_bytes(s.engine);
  if (s.image.size_bytes() < bytes) [[unlikely]] return MemStatus::BadArgument;
  if ((s.ring_size & (s.ring_size - 1)) != 0 || s.ring_size < kMinRing || s.ring_size > kMaxRing) [[unlikely]] return MemStatus::BadArgument;
  if ((s.pml4 & 0xFFF) != 0 || s.pml4 == 0 || s.pml4 >= kDmaLimit39) [[unlikely]] return MemStatus::BadArgument;
  if (s.software_id == 0 || s.software_id > IclContextIds::kLast) [[unlikely]] return MemStatus::BadArgument;
  if (s.power_clock_state != 0 && s.engine != IclEngine::Rcs0) [[unlikely]] return MemStatus::BadArgument;
  if (s.image_ggtt >= k4G || s.ring_ggtt >= k4G) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

intel_mem::ContextSetup IntelIclContext::mem_setup(const IclContextSetup& s) const {
  const IclEngineInfo& info = engine_info(s.engine);
  intel_mem::ContextSetup m;
  m.engine_class = info.engine_class;
  m.instance = info.instance;
  m.flavour = intel_mem::DriverFlavour::I915;
  m.image_ggtt = s.image_ggtt;
  m.ring_ggtt = s.ring_ggtt;
  m.ring_size = s.ring_size;
  m.levels = 4;
  m.root = s.pml4;
  m.power_clock_state = s.power_clock_state;
  return m;   // BB_PER_CTX_PTR, INDIRECT_CTX, INDIRECT_CTX_OFFSET stay 0: Gen11 needs no workaround batches
}

MemStatus IntelIclContext::create(const IclContextSetup& setup) {
  if (MemStatus st = check(setup); st != MemStatus::Ok) [[unlikely]] return st;
  const MemStatus st = logical_.create(mem_setup(setup), setup.image.first(image_bytes(setup.engine) / 4));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  setup_ = setup;
  created_ = true;
  first_request_ = true;
  tail_valid_ = false;
  last_tail_ = 0;
  ring_end_ = 0;
  last_sequence_ = 0;
  return MemStatus::Ok;
}

MemStatus IntelIclContext::create_from_golden(const IclContextSetup& setup, ConstByteView golden) {
  if (MemStatus st = check(setup); st != MemStatus::Ok) [[unlikely]] return st;
  const MemStatus st = logical_.create_from_golden(mem_setup(setup), setup.image.first(image_bytes(setup.engine) / 4), golden);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  setup_ = setup;
  created_ = true;
  first_request_ = true;
  tail_valid_ = false;
  last_tail_ = 0;
  ring_end_ = 0;
  last_sequence_ = 0;
  return MemStatus::Ok;
}

MemStatus IntelIclContext::prepare_submission(uint32_t tail, uint64_t* descriptor) {
  if (!created_) [[unlikely]] return MemStatus::NotReady;
  if (tail >= setup_.ring_size || (tail & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (tail_valid_ && tail == last_tail_) [[unlikely]] return MemStatus::BadArgument;   // 10.4: never the same tail again
  bool force = false;
  MemStatus st = logical_.set_tail(tail, &force);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = context_descriptor(device_, setup_.engine, setup_.image_ggtt, setup_.software_id, force, descriptor);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  last_tail_ = tail;
  tail_valid_ = true;
  return MemStatus::Ok;
}

MemStatus IntelIclContext::repair(uint32_t head, ConstByteView golden) {
  if (!created_) [[unlikely]] return MemStatus::NotReady;
  if (head >= setup_.ring_size || (head & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!golden.empty()) {
    const uint32_t sequence = completed_sequence();
    const MemStatus st = logical_.create_from_golden(mem_setup(setup_), setup_.image.first(image_bytes(setup_.engine) / 4), golden);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    __atomic_store_n(&setup_.image[kPphwspSequenceDword], sequence, __ATOMIC_RELEASE);
  }
  const MemStatus st = logical_.reset_ring(head);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  last_tail_ = head;   // a submission with the tail at HEAD would have nothing to run
  tail_valid_ = true;
  return MemStatus::Ok;
}

uint32_t IntelIclContext::completed_sequence() const {
  if (!created_) return 0;
  return __atomic_load_n(&setup_.image[kPphwspSequenceDword], __ATOMIC_ACQUIRE);
}

uint32_t IntelIclContext::context_control() const {
  if (!created_) return 0;
  return logical_.register_state()[3];
}

// ---------------------------------------------------------------- requests

namespace {

uint32_t render_breadcrumb_flush_flags() {
  return cmd::kPipeControlCsStall | cmd::kPipeControlTlbInvalidate | cmd::kPipeControlTileCacheFlush |
         cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlDepthCacheFlush | cmd::kPipeControlDcFlushEnable;
}
uint32_t render_breadcrumb_write_flags() {
  return cmd::kPipeControlFlushEnable | cmd::kPipeControlCsStall | cmd::kPipeControlQwWrite;
}
// MI_FLUSH_DW with TLB invalidate (9.3) and a post-sync store of 0 to the PPHWSP scratch dword (store-index addressing).
uint32_t xcs_invalidate_flags(IclEngine engine) {
  const intel_mem::EngineClass c = engine_info(engine).engine_class;
  return cmd::kMiInvalidateTlb | cmd::kMiFlushDwStoreIndex | (c == intel_mem::EngineClass::Video ? cmd::kMiInvalidateBsd : 0u);
}

}  // namespace

uint32_t request_dwords(const IclDevice& device, const IclRequest& r) {
  const bool render = r.engine == IclEngine::Rcs0;
  const uint32_t pc = intel_mem::IntelMemCommands::pipe_control_dwords(1100);
  const uint32_t fd = intel_mem::IntelMemCommands::flush_dw_dwords(1100, intel_mem::PostSync::Dword);
  uint32_t n = 0;
  if (render && r.context_workarounds) n += IntelIclWorkarounds::context_workaround_dwords(device);
  if (r.has_batch) {
    if (r.invalidate) n += render ? pc : fd;
    n += 1 + intel_mem::IntelMemCommands::batch_buffer_start_dwords(1100) + 1 + 1;
    if (render && r.flush) n += pc;
  }
  n += render ? 2 * pc : fd;
  n += 1 + 1 + 1 + intel_mem::IntelMemCommands::semaphore_wait_dwords(1100) + 1 + 1 + 1;
  return (n + 1) & ~1u;
}

MemStatus emit_request(const IclDevice& device, const IntelIclWorkarounds* workarounds, const IclRequest& r,
                       intel_mem::IntelMemCommandWriter& w) {
  const bool render = r.engine == IclEngine::Rcs0;
  if (r.context_workarounds && (!render || workarounds == nullptr)) [[unlikely]] return MemStatus::BadArgument;
  if (r.sequence_ggtt == 0 || (r.sequence_ggtt & 7) != 0 || r.sequence_ggtt >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (r.preempt_ggtt == 0 || (r.preempt_ggtt & 3) != 0 || r.preempt_ggtt >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (r.has_batch && ((r.batch & 3) != 0 || (r.mode == intel_mem::BatchMode::User && r.batch >= ppgtt_limit(device.platform())) ||
                      (r.mode == intel_mem::BatchMode::Privileged && r.batch >= k4G))) [[unlikely]] {
    return MemStatus::BadArgument;   // a user batch inside the platform's PPGTT (9.1), the driver's own inside the GGTT
  }
  if (!w.room(request_dwords(device, r))) [[unlikely]] return MemStatus::NoSpace;
  const intel_mem::IntelMemCommands mi(1100);
  MemStatus st = MemStatus::Ok;
  auto step = [&](MemStatus s) {
    if (st == MemStatus::Ok) st = s;
  };
  // 1. The context workaround block (16.3) of a context's first request.
  if (render && r.context_workarounds) step(workarounds->emit_context_workarounds(w));
  if (r.has_batch) {
    // The invalidate before a batch that may read changed buffers.
    if (r.invalidate) {
      if (render) step(emit_render_invalidate(w));
      else step(mi.flush_dw(w, xcs_invalidate_flags(r.engine), intel_mem::PostSync::Dword, kPphwspScratch, 0, false));
    }
    // 2. The batch with arbitration on while it runs.
    step(mi.arb_on_off(w, true));
    step(mi.batch_buffer_start(w, r.batch, r.mode));
    step(mi.arb_on_off(w, false));
    step(mi.noop(w));
    if (render && r.flush) step(emit_render_flush(w));
  }
  // 3. The final breadcrumb.
  if (render) {
    step(mi.pipe_control(w, render_breadcrumb_flush_flags()));
    step(mi.pipe_control(w, render_breadcrumb_write_flags(), r.sequence_ggtt, r.sequence, true));
  } else {
    step(mi.flush_dw(w, 0, intel_mem::PostSync::Dword, r.sequence_ggtt, r.sequence, true));
  }
  step(mi.user_interrupt(w));
  step(mi.arb_on_off(w, true));
  step(mi.arb_check(w));
  step(mi.semaphore_wait(w, r.preempt_ggtt, 0, intel_mem::SemaphoreCompare::Equal, true, true));
  step(mi.noop(w));
  step(mi.arb_check(w));
  step(mi.noop(w));
  if (st == MemStatus::Ok && !w.pad_to(2)) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

// ---------------------------------------------------------------- engine

namespace {

intel_mem::ExeclistConfig execlist_config(const IclEngineConfig& c) {
  const IclEngineInfo& info = engine_info(c.engine);
  intel_mem::ExeclistConfig e;
  e.engine_class = info.engine_class;
  e.instance = info.instance;
  e.flavour = intel_mem::DriverFlavour::I915;
  e.status_page = c.status_page;
  e.status_page_ggtt = c.status_page_ggtt;
  e.msix = false;
  e.clean_status_page = c.clean_status_page;
  return e;
}

}  // namespace

IntelIclEngine::IntelIclEngine(intel_mem::IntelMemUncore& uncore, IntelIclWorkarounds& workarounds, const IclDevice& device,
                               const IclTopology& topology, const IclEngineConfig& config)
    : uncore_(uncore), workarounds_(workarounds), device_(device), topology_(topology), config_(config),
      execlist_(uncore, execlist_config(config)) {}

MemStatus IntelIclEngine::reset_csb_locked() {
  MemStatus st = execlist_.reset_csb();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 10.5: written twice with a read in between (intel_mem wrote it before and after the status page; the read and this write make
  // the second write of the document's sequence).
  const uint32_t pointer = base() + ring::kContextStatusPtr;
  uint32_t value = 0;
  if (!uncore_.read32(pointer, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!uncore_.write32(pointer, kCsbPointerReset)) [[unlikely]] return MemStatus::NoWake;
  preempting_ = false;
  pending_context_ = nullptr;
  return MemStatus::Ok;
}

MemStatus IntelIclEngine::start(bool after_reset, uint32_t* esr) {
  if (!topology_.has(config_.engine)) [[unlikely]] return MemStatus::Unsupported;
  if (config_.status_page.size() < 1024 || (config_.status_page_ggtt & 0xFFF) != 0 || config_.status_page_ggtt == 0 ||
      config_.status_page_ggtt >= k4G) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  kernel::ScopedMutex lock(mutex_);
  started_ = false;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());   // 6.5: the whole sequence with the wells held
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  // Step 1.
  if (!after_reset) {
    const MemStatus st = workarounds_.program_mocs(config_.engine);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // Steps 2 to 6 and the first half of step 7 (intel_mem's execlist start, i915 form).
  uint32_t status = 0;
  MemStatus st = execlist_.start(&status);
  if (esr) *esr = status;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const uint32_t pointer = base() + ring::kContextStatusPtr;
  uint32_t value = 0;
  if (!uncore_.read32(pointer, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (!uncore_.write32(pointer, kCsbPointerReset)) [[unlikely]] return MemStatus::NoWake;
  preempting_ = false;
  pending_context_ = nullptr;
  // Step 8.
  st = workarounds_.apply_engine_lists(config_.engine);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  started_ = true;
  return MemStatus::Ok;
}

MemStatus IntelIclEngine::stop() {
  kernel::ScopedMutex lock(mutex_);
  started_ = false;
  preempting_ = false;
  pending_context_ = nullptr;
  if (!topology_.has(config_.engine)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t mi_mode = base() + 0x9C;
  if (!uncore_.write32(mi_mode, kMiModeStopRing)) [[unlikely]] return MemStatus::NoWake;
  driver::ITimeSource& time = uncore_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    uint32_t value = 0;
    if (!uncore_.read32(mi_mode, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (value & kMiModeIdle) return MemStatus::Ok;
    if (time.now_us() - start >= kStopTimeoutUs) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(2);
  }
}

MemStatus IntelIclEngine::reset_csb() {
  kernel::ScopedMutex lock(mutex_);
  return reset_csb_locked();
}

MemStatus IntelIclEngine::submit_locked(ArrayView<const IclElement> ports, bool preempt) {
  if (!started_) [[unlikely]] return MemStatus::NotReady;
  if (ports.empty() || ports.size() > 2) [[unlikely]] return MemStatus::BadArgument;
  for (const IclElement& p : ports)
    if (p.context == nullptr || !p.context->created() || p.context->engine() != config_.engine) [[unlikely]] return MemStatus::BadArgument;
  if (ports.size() == 2 && ports[0].context == ports[1].context) [[unlikely]] return MemStatus::BadArgument;
  // 10.4 last rule: wait for the acknowledge, unless this resubmits the pending first context (a lite restore).
  if (execlist_.pending() && pending_context_ != ports[0].context) return MemStatus::Busy;

  intel_mem::ExeclistElement elements[2];
  uint32_t prepared = 0;
  MemStatus st = MemStatus::Ok;
  for (const IclElement& p : ports) {
    st = p.context->prepare_submission(p.tail, &elements[prepared].descriptor);
    if (st != MemStatus::Ok) [[unlikely]] break;
    elements[prepared].tag = p.tag;
    ++prepared;
  }
  if (st == MemStatus::Ok) {
    store_fence();   // 10.4 step 2
    const ArrayView<const intel_mem::ExeclistElement> list(elements, prepared);
    st = preempt ? execlist_.preempt(list) : execlist_.submit(list);
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    for (uint32_t i = 0; i < prepared; ++i) ports[i].context->submission_failed();
    return st;
  }
  pending_context_ = ports[0].context;
  return MemStatus::Ok;
}

MemStatus IntelIclEngine::submit(ArrayView<const IclElement> ports) {
  kernel::ScopedMutex lock(mutex_);
  return submit_locked(ports, false);
}

MemStatus IntelIclEngine::preempt(ArrayView<const IclElement> ports, uint64_t now_us) {
  kernel::ScopedMutex lock(mutex_);
  const MemStatus st = submit_locked(ports, true);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  preempting_ = true;
  preempt_since_us_ = now_us;
  return MemStatus::Ok;
}

bool IntelIclEngine::preempt_timed_out(uint64_t now_us) const {
  kernel::ScopedMutex lock(mutex_);
  return preempting_ && execlist_.pending() && now_us - preempt_since_us_ >= config_.preempt_timeout_us;
}

MemStatus IntelIclEngine::process_csb(ArrayView<intel_mem::ExeclistEvent> events, uint32_t* count) {
  kernel::ScopedMutex lock(mutex_);
  const MemStatus st = execlist_.process_csb(events, count);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!execlist_.pending()) {
    preempting_ = false;
    pending_context_ = nullptr;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_icl
