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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpContextState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"

namespace hardware::intel_xelp {

namespace uc = intel_uc;
using intel_mem::EngineClass;
using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPage = 4096;
// GuCHuC.md 5.1: DIST_DBS_POPULATED (generic_gt_sysinfo[2] on Gen12 integrated parts).
constexpr uint32_t kDistDbsPopulated = 0xd08;
// The CT receive path's notes about the context run_once() drives.
constexpr uint32_t kEventEnabled = 1u << 0, kEventDisabled = 1u << 1, kEventDeregistered = 1u << 2, kEventBanned = 1u << 3;

MemStatus status_of(uc::UcSubmitStatus status) {
  switch (status) {
    case uc::UcSubmitStatus::Ok: return MemStatus::Ok;
    case uc::UcSubmitStatus::BadArgument: return MemStatus::BadArgument;
    case uc::UcSubmitStatus::NoIds: return MemStatus::NoSpace;
    case uc::UcSubmitStatus::OutOfMemory: return MemStatus::OutOfMemory;
    case uc::UcSubmitStatus::QueueTimeout: return MemStatus::Timeout;
    case uc::UcSubmitStatus::NotSupported: return MemStatus::Unsupported;
    case uc::UcSubmitStatus::WrongState:
    case uc::UcSubmitStatus::Banned:
    case uc::UcSubmitStatus::Transport:
    case uc::UcSubmitStatus::QueueError: return MemStatus::Invalid;
  }
  return MemStatus::Invalid;
}

// The register-state block of 10.2 (generated): through its MI_BATCH_BUFFER_END.
uint32_t register_state_bytes(EngineClass engine_class) {
  const ArrayView<const context_state::Dword> table = engine_class == EngineClass::Render
                                                          ? ArrayView<const context_state::Dword>(context_state::kRender)
                                                          : ArrayView<const context_state::Dword>(context_state::kNonRender);
  uint32_t end = 0;
  for (const context_state::Dword& d : table) end = d.kind == context_state::Kind::End ? d.index : end;
  return (end + 1) * 4;
}

}  // namespace

const char* xelp_uc_state_name(XeLpUcState state) {
  switch (state) {
    case XeLpUcState::Off: return "off";
    case XeLpUcState::Running: return "running";
    case XeLpUcState::Missing: return "firmware missing";
    case XeLpUcState::Failed: return "failed";
  }
  return "?";
}

uint8_t xelp_guc_class(EngineClass engine_class) {
  switch (engine_class) {
    case EngineClass::Render: return uc::kUcClassRender;
    case EngineClass::Video: return uc::kUcClassVideoDecode;
    case EngineClass::VideoEnhance: return uc::kUcClassVideoEnhance;
    case EngineClass::Copy: return uc::kUcClassCopy;
    default: return 0xff;
  }
}

uc::UcGucOptions xelp_uc_options(const XeLpFeatures& features) {
  uc::UcGucOptions o;
  o.disable_guc = features.guc_policy == GucPolicy::None;
  o.disable_huc = features.guc_policy == GucPolicy::None;
  o.disable_gsc = true;   // these parts have no GSC firmware to load (section 8 lists none; DG1's GSC is 13.4's HECI2)
  o.slpc = features.guc_policy == GucPolicy::GucSubmission;
  return o;
}

uc::UcAdsGolden xelp_golden_size(const XeLpIdentity& identity, EngineClass engine_class) {
  intel_mem::ContextImageLayout layout;
  if (xelp_guc_class(engine_class) == 0xff ||
      intel_mem::context_image_layout(mem_device(identity), engine_class, intel_mem::DriverFlavour::I915, &layout) != MemStatus::Ok ||
      layout.image_pages < 2) [[unlikely]]
    return uc::UcAdsGolden{};
  return uc::UcAdsGolden{(layout.image_pages - 1) * kPage, register_state_bytes(engine_class)};
}

// ---------------------------------------------------------------- GGTT and forcewake for the GuC unit

IntelXeLpUcGgtt::~IntelXeLpUcGgtt() {
  for (Slot& slot : slots_) {
    if (!slot.live) continue;
    (void)ggtt_.release(slot.ggtt);
    slot.memory.release();
    slot.live = false;
  }
}

bool IntelXeLpUcGgtt::allocate(uint64_t bytes, uc::UcMemoryPlace, uc::UcGgttBlock* out) {
  if (bytes == 0 || bytes > (uint64_t{1} << 32) || out == nullptr) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  uint32_t index = kBlocks;
  for (uint32_t i = 0; i < kBlocks; ++i) {
    if (!slots_[i].live) {
      index = i;
      break;
    }
  }
  if (index == kBlocks) [[unlikely]] return false;
  Slot& slot = slots_[index];
  const uint64_t rounded = (bytes + kPage - 1) & ~uint64_t{kPage - 1};
  if (!slot.memory.allocate(allocator_, rounded, kPage)) [[unlikely]] return false;   // zeroed
  slot.memory.clean();
  intel_mem::GgttPlacement placement;
  placement.guc = true;
  uint64_t address = 0;
  if (ggtt_.allocate(rounded, placement, &address) != MemStatus::Ok) [[unlikely]] {
    slot.memory.release();
    return false;
  }
  if (ggtt_.bind_contiguous(address, slot.memory.bus(), rounded, intel_mem::CacheLevel::Cached) != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_.release(address);
    slot.memory.release();
    return false;
  }
  slot.ggtt = address;
  slot.live = true;
  out->cpu = slot.memory.view();
  out->ggtt = address;
  out->cookie = index;
  return true;
}

void IntelXeLpUcGgtt::release(const uc::UcGgttBlock& block) {
  kernel::ScopedMutex lock(mutex_);
  if (block.cookie >= kBlocks) [[unlikely]] return;
  Slot& slot = slots_[block.cookie];
  if (!slot.live || slot.ggtt != block.ggtt) [[unlikely]] return;
  (void)ggtt_.release(slot.ggtt);   // the entries go back to scratch before the memory is given back
  slot.memory.release();
  slot.ggtt = 0;
  slot.live = false;
}

uint32_t IntelXeLpUcGgtt::live() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Slot& slot : slots_) n += slot.live ? 1u : 0u;
  return n;
}

bool IntelXeLpUcForcewake::get_all() { return forcewake_.get(forcewake_.domains()) == intel_mem::ForcewakeStatus::Ok; }

void IntelXeLpUcForcewake::put_all() { forcewake_.put(forcewake_.domains()); }

// ---------------------------------------------------------------- the GuC

IntelXeLpUc::IntelXeLpUc(const XeLpUcResources& resources, IXeLpUcHost& host, const XeLpIdentity& identity, const XeLpTopology& topology,
                         ArrayView<const XeLpEngine> engines)
    : resources_(resources),
      host_(host),
      identity_(identity),
      topology_(topology),
      platform_(uc_platform(identity)),
      submission_mode_(features_of(identity).guc_policy == GucPolicy::GucSubmission),
      options_(xelp_uc_options(features_of(identity))) {
  engine_count_ = engines.size() < kMaxXeLpEngines ? static_cast<uint32_t>(engines.size()) : kMaxXeLpEngines;
  for (uint32_t i = 0; i < engine_count_; ++i) engines_[i] = engines[i];
  build_engines();
}

// GuCHuC.md 8.4: the engines and their save/restore registers. Logical instances number the present engines of a class in order.
void IntelXeLpUc::build_engines() {
  const uint8_t uncached = mocs_table(features_of(identity_).mocs).uncached;
  uint8_t next_logical[uc::kUcEngineClasses] = {};
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const XeLpEngine& e = engines_[i];
    const uint8_t cls = xelp_guc_class(e.engine_class);
    uc::UcAdsEngine& a = ads_engines_[i];
    if (cls == 0xff) [[unlikely]] {
      engines_ok_ = false;
      continue;
    }
    a.guc_class = cls;
    a.physical = e.instance;
    a.logical = next_logical[cls]++;
    a.mmio_base = e.base;
    uint32_t count = 0;
    XeLpWorkaroundList list;
    if (!engine_workarounds(identity_, e.engine_class, e.base, uncached, &list)) [[unlikely]] {
      engines_ok_ = false;
      continue;
    }
    for (const XeLpWorkaround& w : list.view()) {
      if (count >= kMaxRegisters) [[unlikely]] {
        engines_ok_ = false;
        break;
      }
      uint32_t flags = w.kind == WaKind::Masked ? uc::kUcRegMasked : 0u;
      // A steered register is restored on the replica the driver reads (6.3 step 1: slice 0, the first present DSS).
      if (w.steered) flags |= uc::uc_reg_steering(0, topology_.first_dss());
      registers_[i][count++] = uc::UcMmioReg{w.offset, flags};
    }
    for (uint32_t slot = 0; slot < reg::eng::kForceToNonprivCount; ++slot) {
      if (count >= kMaxRegisters) [[unlikely]] {
        engines_ok_ = false;
        break;
      }
      registers_[i][count++] = uc::UcMmioReg{e.base + reg::eng::kForceToNonpriv + slot * reg::eng::kForceToNonprivStride, 0};
    }
    register_count_[i] = count;
    a.registers = ArrayView<const uc::UcMmioReg>(registers_[i], count);
  }
}

ArrayView<const uc::UcMmioReg> IntelXeLpUc::engine_registers(uint32_t engine) const {
  if (engine >= engine_count_) return ArrayView<const uc::UcMmioReg>();
  return ArrayView<const uc::UcMmioReg>(registers_[engine], register_count_[engine]);
}

XeLpUcState IntelXeLpUc::settle(uc::UcGucError error) {
  if (guc_.has_value()) failure_ = guc_->failure();
  if (error == uc::UcGucError::Ok) {
    set_state(XeLpUcState::Running);
    return XeLpUcState::Running;
  }
  // Nothing of a failed attempt is kept: the GuC soft-reset (where it answers) and every shared object given back.
  drop_context();
  submit_.reset();
  if (guc_.has_value()) {
    guc_->unload();
    guc_.reset();
  }
  const XeLpUcState state = error == uc::UcGucError::FirmwareMissing ? XeLpUcState::Missing : XeLpUcState::Failed;
  set_state(state);
  return state;
}

XeLpUcState IntelXeLpUc::start() {
  if (guc_.has_value()) return state();
  if (!resources_.mmio || !resources_.time || !resources_.allocator || !resources_.ggtt || !resources_.forcewake || !engines_ok_ ||
      engine_count_ == 0 || features_of(identity_).guc_policy == GucPolicy::None) [[unlikely]] {
    failure_ = uc::UcGucFailure();
    set_state(XeLpUcState::Failed);
    return XeLpUcState::Failed;
  }
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  uc::UcGucResources r;
  r.gt = resources_.mmio;
  r.time = resources_.time;
  r.allocator = resources_.allocator;
  r.ggtt = resources_.ggtt;
  r.forcewake = resources_.forcewake;
  r.firmware = resources_.firmware;
  guc_.emplace(r, static_cast<uc::IUcGucOwner&>(*this), platform_, options_);   // (a private base: converted here)
  const uc::UcGucError error = guc_->init();
  if (error == uc::UcGucError::NotSupported) [[unlikely]] {
    // No GuC file for this platform at all (the GuCHuC unit's table): the same as missing for a part that needs one.
    return settle(uc::UcGucError::FirmwareMissing);
  }
  return settle(error);
}

void IntelXeLpUc::stop() {
  drop_context();
  submit_.reset();
  if (guc_.has_value()) {
    guc_->unload();
    guc_.reset();
  }
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  set_state(XeLpUcState::Off);
}

uc::UcGucError IntelXeLpUc::suspend() {
  if (!guc_.has_value() || state() != XeLpUcState::Running) [[unlikely]] return uc::UcGucError::WrongPhase;
  // GuCHuC.md 15.3: every context's GuC state is gone with the soft reset; none outlives a suspend here (the GT is idle, 15.5 step 1).
  if (submit_.has_value()) submit_->reset_all_contexts();
  drop_context();
  return guc_->suspend();
}

XeLpUcState IntelXeLpUc::resume() {
  if (!guc_.has_value()) [[unlikely]] return state();
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  return settle(guc_->resume());
}

XeLpUcState IntelXeLpUc::after_gt_reset() {
  if (!guc_.has_value()) [[unlikely]] return state();
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  if (submit_.has_value()) submit_->reset_all_contexts();
  drop_context();
  in_gt_reset_ = true;
  const uc::UcGucError error = guc_->recover();
  in_gt_reset_ = false;
  return settle(error);
}

void IntelXeLpUc::interrupt(uint16_t bits) {
  if (!guc_.has_value() || bits == 0) return;
  guc_->handle_interrupt(bits);
}

void IntelXeLpUc::service() {
  if (!guc_.has_value() || state() != XeLpUcState::Running) return;
  guc_->handle_interrupt(uc::kGucIntrGuc2Host);
  if (submit_.has_value()) (void)submit_->check_timeouts();
  if (__atomic_exchange_n(&log_pending_, 0u, __ATOMIC_ACQ_REL) == 0) return;
  (void)guc_->log().flush(&guc_->ct(), this);   // NothingToDo or a transport error: the GuC asks again
}

bool IntelXeLpUc::slpc_running() {
  if (!guc_.has_value() || state() != XeLpUcState::Running) return false;
  uc::UcSlpc* slpc = guc_->slpc();
  return slpc != nullptr && slpc->running() && !guc_->degraded().slpc;
}

bool IntelXeLpUc::guc_controls_rc6() { return slpc_running() && !guc_->degraded().gucrc; }

uc::UcFirmwareState IntelXeLpUc::huc_state() const {
  return guc_.has_value() ? guc_->huc_firmware().state() : uc::UcFirmwareState::NotSupported;
}

bool IntelXeLpUc::huc_authenticated() {
  if (!guc_.has_value() || state() != XeLpUcState::Running || guc_->phase() != uc::UcGucPhase::Running) return false;
  const uint32_t value = resources_.mmio->read32(kHucLoadInfo);
  return value != kAllOnes && (value & kHucAuthenticated) != 0;
}

// ---------------------------------------------------------------- GuC submission

bool IntelXeLpUc::make_submission() {
  if (submit_.has_value()) return true;
  if (!guc_.has_value()) [[unlikely]] return false;
  // GuCHuC.md 1.3: on graphics 12.0 and later the unit follows xe, whose work-queue layout is not i915's.
  submit_.emplace(*resources_.allocator, guc_->ct(), *resources_.time, guc_->guc_firmware().submission_version(), false);
  submit_->set_listener(this);
  if (submit_->init(*resources_.ggtt, guc_->ggtt_floor(), guc_->ggtt_top()) != uc::UcSubmitStatus::Ok) [[unlikely]] {
    submit_.reset();
    return false;
  }
  return true;
}

void IntelXeLpUc::drop_context() {
  if (!submit_.has_value()) {
    context_ = uc::UcGucContext();
    return;
  }
  if (context_.guc_id() != uc::kUcGucIdInvalid) {
    // Only reached with the GuC gone (reset, suspend, unload, a failed load): its state for the context is lost, so the ids are freed
    // without a message.
    submit_->reset_all_contexts();
    (void)submit_->forget(context_);
  }
  context_ = uc::UcGucContext();
}

template <typename Done>
bool IntelXeLpUc::wait(uint64_t timeout_us, Done done) {
  return driver::IRegisterSpace::poll(*resources_.time, timeout_us, kPollUs, [&] {
    guc_->handle_interrupt(uc::kGucIntrGuc2Host);
    if (done()) return true;
    (void)submit_->check_timeouts();
    return false;
  });
}

MemStatus IntelXeLpUc::run_once(const XeLpEngine& engine, uint8_t logical, uint64_t descriptor, ArrayView<uint32_t> breadcrumb, uint32_t value,
                                uint64_t timeout_us, XeLpUcRunReport* report) {
  XeLpUcRunReport local;
  XeLpUcRunReport& r = report ? *report : local;
  r = XeLpUcRunReport{};
  if (!submission_mode_ || !guc_.has_value() || guc_->ct().enabled() == false) [[unlikely]] return MemStatus::NotReady;
  const uint8_t cls = xelp_guc_class(engine.engine_class);
  if (cls == 0xff || breadcrumb.size() != 1 || logical >= 32 || descriptor == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!make_submission()) [[unlikely]] return MemStatus::OutOfMemory;
  if (context_.guc_id() != uc::kUcGucIdInvalid) [[unlikely]] return MemStatus::Busy;   // a context of a failed run is still registered

  // 10.5: the policies of 10.7 for the class; kernel priority.
  const XeLpSchedulingParameters sched = scheduling_parameters(engine.engine_class);
  context_ = uc::UcGucContext();
  context_.guc_class = cls;
  context_.submit_mask = 1u << logical;
  context_.descriptor = descriptor;
  context_.policies.quantum_us = sched.timeslice_ms * 1000;
  context_.policies.preempt_timeout_us = sched.preempt_timeout_ms * 1000;
  context_.policies.priority = uc::UcPriority::Kernel;
  __atomic_store_n(&context_events_, 0u, __ATOMIC_RELEASE);
  auto events = [this] { return __atomic_load_n(&context_events_, __ATOMIC_ACQUIRE); };

  r.submit = submit_->register_context(context_);
  if (r.submit != uc::UcSubmitStatus::Ok) [[unlikely]] {
    if (context_.guc_id() != uc::kUcGucIdInvalid) (void)submit_->forget(context_);
    context_ = uc::UcGucContext();
    return status_of(r.submit);
  }
  r.guc_id = context_.guc_id();
  driver::ITimeSource& time = *resources_.time;
  const uint64_t start = time.now_us();
  r.submit = submit_->enable(context_);
  if (r.submit != uc::UcSubmitStatus::Ok) [[unlikely]] {
    ask_reset();   // registered and not enabled: only a reset clears the GuC's state for it
    return status_of(r.submit);
  }
  const ByteView crumb_bytes = breadcrumb.cast<uint8_t>();
  const bool completed = wait(timeout_us, [&] {
    driver::dma_invalidate(crumb_bytes);
    return __atomic_load_n(&breadcrumb[0], __ATOMIC_ACQUIRE) == value || (events() & kEventBanned) != 0;
  });
  r.waited_us = time.now_us() - start;
  r.enabled = (events() & kEventEnabled) != 0;
  r.completed = completed && (events() & kEventBanned) == 0;
  // Disable: at once when the context did not finish (10.3: a 1 us preemption timeout first), then the switch-out and the deregistration.
  r.submit = submit_->disable(context_, !r.completed);
  if (r.submit == uc::UcSubmitStatus::Ok) {
    r.switched_out = wait(uc::kUcModeChangeTimeoutUs, [&] { return (events() & (kEventDisabled | kEventBanned)) != 0; }) &&
                     (events() & kEventDisabled) != 0;
  }
  if (r.switched_out) {
    r.submit = submit_->deregister(context_);
    if (r.submit == uc::UcSubmitStatus::Ok)
      r.deregistered = wait(uc::kUcModeChangeTimeoutUs, [&] { return (events() & kEventDeregistered) != 0; });
  }
  if (r.deregistered) context_ = uc::UcGucContext();
  if (!r.completed) [[unlikely]] {
    if (!r.deregistered) ask_reset();
    return (events() & kEventBanned) != 0 ? MemStatus::Invalid : MemStatus::Timeout;
  }
  if (!r.enabled || !r.switched_out || !r.deregistered) [[unlikely]] {
    ask_reset();
    return r.submit != uc::UcSubmitStatus::Ok ? status_of(r.submit) : MemStatus::Timeout;
  }
  return MemStatus::Ok;
}

void IntelXeLpUc::ask_reset() {
  __atomic_add_fetch(&resets_asked_, 1u, __ATOMIC_RELAXED);
  if (__atomic_exchange_n(&reset_pending_, 1u, __ATOMIC_ACQ_REL) == 0) host_.uc_reset_wanted();
}

// ---------------------------------------------------------------- IUcGucOwner

bool IntelXeLpUc::discover(ConstByteView, uc::UcGucGtDescription* out) {
  // The engines come from the fuses (7.2), which the GT has decoded; Alder Lake P's hardware-configuration table describes the same GT and
  // is not needed for anything section 8 asks of the driver.
  if (engine_count_ == 0 || !engines_ok_) [[unlikely]] return false;
  out->ads.engines = ArrayView<const uc::UcAdsEngine>(ads_engines_, engine_count_);
  if (submission_mode_) {
    for (uint32_t i = 0; i < engine_count_; ++i) {
      const uint8_t cls = ads_engines_[i].guc_class;
      if (out->ads.golden[cls].context_bytes != 0) continue;   // one image per class
      out->ads.golden[cls] = xelp_golden_size(identity_, engines_[i].engine_class);
      if (out->ads.golden[cls].context_bytes == 0) [[unlikely]] return false;
    }
  }
  out->fill.slice_count = static_cast<uint32_t>(__builtin_popcount(topology_.slice_mask));
  out->fill.vdbox_sfc_mask = topology_.video_sfc;
  const uint32_t dbs = resources_.mmio->read32(kDistDbsPopulated);
  if (dbs == kAllOnes) [[unlikely]] return false;   // the device stopped answering
  out->fill.dist_dbs_populated = dbs;
  out->opt_in.exposed_compute_engines = 0;   // Xe-LP has no compute engine (1.3)
  out->pxp_ctl = features_of(identity_).pxp;   // FEATURE bit 1: i915's PXP platforms before Meteor Lake (13.3)
  return true;
}

bool IntelXeLpUc::record_golden_contexts(uc::UcAds& ads) {
  // Execlists with the GuC for the HuC only: the GuC never schedules a context and the ADS has no golden area (discover()).
  if (!submission_mode_) return true;
  return host_.uc_record_golden(*this, ads);
}

bool IntelXeLpUc::reset_gt() {
  // after_gt_reset() calls recover() after the GT's own full reset (15.4), so the reset is done; any other reload asks the GT for one.
  if (in_gt_reset_) return host_.uc_reset_gt();
  return false;
}

void IntelXeLpUc::guc_restarted() {
  // GuCHuC.md 15.3: re-register what still has work. The only context this object registers is run_once()'s, which is never left
  // registered across a reload (drop_context() forgot it), so there is nothing to re-register.
}

void IntelXeLpUc::reset_requested(uc::UcGucResetCause) { ask_reset(); }

void IntelXeLpUc::on_guc_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  if (submit_.has_value() && submit_->handle_event(action, data0, payload)) return;
  // TLB and page-fault events belong to features these parts do not use (GuCHuC.md 9): counted.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

void IntelXeLpUc::on_fast_request_failed(uint16_t, uint16_t action, uint16_t error, uint16_t) {
  __atomic_add_fetch(&refused_requests_, 1u, __ATOMIC_RELAXED);
  if (submit_.has_value()) submit_->fast_request_failed(action, error);
}

void IntelXeLpUc::log_work_ready() { __atomic_store_n(&log_pending_, 1u, __ATOMIC_RELEASE); }

void IntelXeLpUc::gsc_load_ready() {
  // disable_gsc: the GuCHuC unit selects no GSC file for these parts; counted if a GuC ever says otherwise.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

// ---------------------------------------------------------------- IUcSubmissionListener (CT receive path)

void IntelXeLpUc::on_mode_done(uc::UcGucContext& context, bool enabled) {
  if (&context != &context_) return;
  __atomic_fetch_or(&context_events_, enabled ? kEventEnabled : kEventDisabled, __ATOMIC_ACQ_REL);
}

void IntelXeLpUc::on_deregistered(uc::UcGucContext& context) {
  if (&context != &context_) return;
  __atomic_fetch_or(&context_events_, kEventDeregistered, __ATOMIC_ACQ_REL);
}

void IntelXeLpUc::on_banned(uc::UcGucContext& context, uc::UcBanReason) {
  if (&context == &context_) __atomic_fetch_or(&context_events_, kEventBanned, __ATOMIC_ACQ_REL);
}

void IntelXeLpUc::on_unattributed_cat_error(uint32_t) { __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED); }

void IntelXeLpUc::on_gt_reset(uc::UcGtResetReason, uint32_t, uint32_t, uint32_t) { ask_reset(); }

void IntelXeLpUc::on_group_synced(uc::UcGucContext&) {
  // Multi-queue groups are Xe3's (GuCHuC.md 10.8): never registered here.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

void IntelXeLpUc::on_log_data(uc::UcLogSection, ConstByteView first, ConstByteView second, bool) {
  // No log consumer exists in the kernel yet: the bytes are counted and the GuC's buffer handed back.
  __atomic_add_fetch(&log_bytes_, first.size() + second.size(), __ATOMIC_RELAXED);
}

}  // namespace hardware::intel_xelp
