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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_xelp {

using intel_mem::EngineClass;
using intel_mem::ForcewakeStatus;
using intel_mem::MemStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPage = 4096;
// EXECLIST_STATUS low (decoded by the wave 1 unit for gen 11 and later): bits 3 and 4 a valid queue, bit 7 a context active.
constexpr uint32_t kExeclistBusyBits = (1u << 3) | (1u << 4) | (1u << 7);
constexpr uint32_t kRingValid = 1u << 0;
constexpr uint32_t kRingOffsetBits = 0x001FFFFCu;
}  // namespace

// The one place a DMA buffer's bytes are taken as 32-bit words. Safe: DmaBuffer::allocate aligns every block to at least a cache line
// (so to 4 bytes) and rounds its size up to that alignment (a multiple of 4); the words live as long as the buffer does, and any bit
// pattern is a valid uint32_t.
ArrayView<uint32_t> dma_dwords(const driver::DmaBuffer& buffer) {
  const ByteView bytes = buffer.view();
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// ---------------------------------------------------------------- GPU buffers

MemStatus IntelXeLpGpuBuffer::allocate(allocators::IAllocator& allocator, intel_mem::IntelMemGgtt& ggtt, uint64_t bytes) {
  release();
  if (bytes == 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t rounded = (bytes + kPage - 1) & ~uint64_t{kPage - 1};
  if (!memory_.allocate(allocator, rounded, kPage)) [[unlikely]] return MemStatus::OutOfMemory;
  uint64_t address = 0;
  MemStatus st = ggtt.allocate(rounded, intel_mem::GgttPlacement{}, &address);
  if (st != MemStatus::Ok) [[unlikely]] {
    memory_.release();
    return st;
  }
  st = ggtt.bind_contiguous(address, memory_.bus(), rounded, intel_mem::CacheLevel::Cached);
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)ggtt.release(address);
    memory_.release();
    return st;
  }
  ggtt_ = &ggtt;
  address_ = address;
  return MemStatus::Ok;
}

void IntelXeLpGpuBuffer::release() {
  if (ggtt_) (void)ggtt_->release(address_);   // the entries go back to scratch first
  ggtt_ = nullptr;
  address_ = 0;
  memory_.release();
}

// ---------------------------------------------------------------- set-up

uint32_t xelp_class_index(EngineClass engine_class) {
  switch (engine_class) {
    case EngineClass::Render: return 0;
    case EngineClass::Copy: return 1;
    case EngineClass::Video: return 2;
    case EngineClass::VideoEnhance: return 3;
    default: return kXeLpClasses;
  }
}

uint64_t IntelXeLpGtHardware::default_context_timeout_us(EngineClass engine_class) {
  return uint64_t{scheduling_parameters(engine_class).preempt_timeout_ms} * 1000;
}

IntelXeLpGtHardware::IntelXeLpGtHardware(const XeLpGtHardwareConfig& config)
    : identity_(config.identity), features_(features_of(config.identity)), device_(mem_device(config.identity)), config_(config),
      mocs_(mocs_table(features_.mocs)), policy_(config.execlists_only ? GucPolicy::None : features_.guc_policy) {}

bool IntelXeLpGtHardware::guc_submission() const {
  return uc_ && uc_->submission() && uc_->state() == XeLpUcState::Running;
}

// The forcewake and uncore objects for `fused` (null: every well of the platform). They replace the current ones only when both were
// made, so a failed rebuild leaves the GT reachable through the old pair.
MemStatus IntelXeLpGtHardware::build_uncore(const XeLpTopology* fused) {
  allocators::IAllocator& allocator = *config_.allocator;
  UniquePointer<intel_mem::IntelMemForcewake> forcewake =
      UniquePointer<intel_mem::IntelMemForcewake>::make(allocator, *config_.registers, *config_.time, forcewake_config(identity_, fused));
  if (!forcewake) [[unlikely]] return MemStatus::OutOfMemory;
  UniquePointer<intel_mem::IntelMemUncore> uncore =
      UniquePointer<intel_mem::IntelMemUncore>::make(allocator, *config_.registers, *config_.time, *forcewake, device_);
  if (!uncore) [[unlikely]] return MemStatus::OutOfMemory;
  uncore_ = util::move(uncore);   // (the old uncore goes first: it refers to the old forcewake object)
  forcewake_ = util::move(forcewake);
  return MemStatus::Ok;
}

MemStatus IntelXeLpGtHardware::prepare() {
  if (!identity_.valid() || !config_.registers || !config_.gtt || !config_.config || !config_.time || !config_.allocator) [[unlikely]]
    return MemStatus::BadArgument;
  if (uncore_) return MemStatus::Ok;
  if (MemStatus st = build_uncore(nullptr); st != MemStatus::Ok) [[unlikely]] return st;
  pcode_ = UniquePointer<intel_mem::IntelMemPcode>::make(*config_.allocator, *config_.registers, *config_.time, device_);
  if (!pcode_) [[unlikely]] {
    teardown();
    return MemStatus::OutOfMemory;
  }
  return MemStatus::Ok;
}

void IntelXeLpGtHardware::drop_fused_parts() {
  for (uint32_t i = 0; i < engine_count_; ++i) {
    engines_[i].execlist.reset();
    engines_[i].status_page.release();
    engines_[i].started = false;
  }
  engine_count_ = 0;
  drop_uc();
  for (UniquePointer<intel_mem::IntelMemGoldenContext>& g : golden_) g.reset();
  for (XeLpDefaultContextReport& r : default_reports_) r = XeLpDefaultContextReport{};
  kernel_vm_.reset();
  ggtt_.reset();
  scratch_.release();
  rps_.reset();
  rc6_.reset();
  interrupts_.reset();
  tlb_.reset();
  mcr_.reset();
  fused_ = false;
}

void IntelXeLpGtHardware::teardown() {
  forcewake_release();
  drop_fused_parts();
  pcode_.reset();
  uncore_.reset();
  forcewake_.reset();
}

// ---------------------------------------------------------------- 7.1 steps 2 to 4

MemStatus IntelXeLpGtHardware::wait_pcode() {
  if (!pcode_) [[unlikely]] return MemStatus::NotReady;
  XeLpPcode pcode(*config_.registers, *config_.time, *pcode_);
  switch (pcode.wait_dg1_init()) {
    case XeLpPcode::InitResult::Ready: pcode_retried_ = false; return MemStatus::Ok;
    case XeLpPcode::InitResult::ReadyAfterRetry: pcode_retried_ = true; return MemStatus::Ok;
    case XeLpPcode::InitResult::Defer: return MemStatus::NotReady;
    case XeLpPcode::InitResult::Dead: return MemStatus::Dead;
  }
  return MemStatus::Invalid;
}

MemStatus IntelXeLpGtHardware::probe_local_memory() {
  if (!uncore_) [[unlikely]] return MemStatus::NotReady;
  memory_probed_ = false;
  const MemStatus st = probe_memory(identity_, *uncore_, config_.config, config_.bar2_bytes, &memory_);
  memory_probed_ = st == MemStatus::Ok;
  return st;
}

MemStatus IntelXeLpGtHardware::forcewake_hold() {
  if (!forcewake_ || !uncore_) [[unlikely]] return MemStatus::NotReady;
  if (held_) return MemStatus::Ok;
  // 6.1: every request register cleared, then the wells woken and held.
  const ForcewakeStatus reset = forcewake_->reset();
  if (reset != ForcewakeStatus::Ok) [[unlikely]] return reset == ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::Timeout;
  if (!uncore_->start()) [[unlikely]] return MemStatus::Dead;
  const ForcewakeStatus got = forcewake_->get(forcewake_->domains());
  if (got != ForcewakeStatus::Ok) [[unlikely]] return got == ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::NoWake;
  held_ = true;
  return MemStatus::Ok;
}

void IntelXeLpGtHardware::forcewake_release() {
  if (!held_) return;
  held_ = false;
  if (forcewake_) forcewake_->put_now(forcewake_->domains());
}

MemStatus IntelXeLpGtHardware::build_fused_parts() {
  allocators::IAllocator& allocator = *config_.allocator;
  mcr_ = UniquePointer<intel_mem::IntelMemMcr>::make(allocator, *uncore_, topology_.steering());
  if (!mcr_) [[unlikely]] return MemStatus::OutOfMemory;
  tlb_ = UniquePointer<intel_mem::IntelMemTlb>::make(allocator, *uncore_, mcr_.get());
  if (!tlb_) [[unlikely]] return MemStatus::OutOfMemory;
  interrupts_ = UniquePointer<IntelXeLpInterrupts>::make(allocator, *uncore_, identity_, topology_, XeLpInterruptConfig{});
  if (!interrupts_) [[unlikely]] return MemStatus::OutOfMemory;
  rc6_ = UniquePointer<intel_mem::IntelMemRc6>::make(allocator, *uncore_, pcode_.get(), rc6_config(topology_, false));
  if (!rc6_) [[unlikely]] return MemStatus::OutOfMemory;
  XeLpEngine list[kMaxXeLpEngines];
  engine_count_ = present_engines(identity_, topology_, ArrayView<XeLpEngine>(list, kMaxXeLpEngines));
  for (uint32_t i = 0; i < engine_count_; ++i) engines_[i].engine = list[i];
  fused_ = true;
  return MemStatus::Ok;
}

MemStatus IntelXeLpGtHardware::read_fuses() {
  if (!uncore_) [[unlikely]] return MemStatus::NotReady;
  drop_fused_parts();
  XeLpTopology topology;
  MemStatus st = read_topology(*uncore_, identity_, &topology);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  topology_ = topology;
  // 6.1: from here on only the wells of the boxes that exist. The hold moves to the new forcewake object.
  const bool was_held = held_;
  forcewake_release();
  st = build_uncore(&topology_);
  if (st != MemStatus::Ok) [[unlikely]] {
    if (was_held && forcewake_->get(forcewake_->domains()) == ForcewakeStatus::Ok) held_ = true;   // the old pair, held again
    return st;
  }
  if (!uncore_->start()) [[unlikely]] return MemStatus::Dead;
  if (was_held) {
    const ForcewakeStatus got = forcewake_->get(forcewake_->domains());
    if (got != ForcewakeStatus::Ok) [[unlikely]] return got == ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::NoWake;
    held_ = true;
  }
  st = build_fused_parts();
  if (st != MemStatus::Ok) [[unlikely]] drop_fused_parts();
  return st;
}

// 7.1 step 5 asks for a reset "if the previous owner left engines running" without saying how to tell (status file). An engine counts as
// running when its legacy ring is valid with work between head and tail, or its execlist status shows a valid queue or an active context.
// A register that cannot be read counts as running: the reset then finds out whether the GT answers.
bool IntelXeLpGtHardware::engines_running() {
  if (!uncore_ || !fused_) [[unlikely]] return true;
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const uint32_t base = engines_[i].engine.base;
    uint32_t ctl = 0, head = 0, tail = 0, status = 0;
    if (!uncore_->read32(base + reg::eng::kRingCtl, &ctl) || !uncore_->read32(base + reg::eng::kRingHead, &head) ||
        !uncore_->read32(base + reg::eng::kRingTail, &tail) || !uncore_->read32(base + reg::eng::kExeclistStatusLow, &status)) [[unlikely]]
      return true;
    if (ctl == kAllOnes || status == kAllOnes) [[unlikely]] return true;
    const bool ring_busy = (ctl & kRingValid) != 0 && ((head ^ tail) & kRingOffsetBits) != 0;
    if (ring_busy || (status & kExeclistBusyBits) != 0) return true;
  }
  return false;
}

MemStatus IntelXeLpGtHardware::disable_rc6() {
  if (!uncore_) [[unlikely]] return MemStatus::NotReady;
  return intel_xelp::disable_rc6(*uncore_);
}

MemStatus IntelXeLpGtHardware::disable_interrupts() {
  if (!interrupts_) [[unlikely]] return MemStatus::NotReady;
  return interrupts_->disable();
}

MemStatus IntelXeLpGtHardware::enable_interrupts() {
  if (!interrupts_) [[unlikely]] return MemStatus::NotReady;
  return interrupts_->enable();
}

MemStatus IntelXeLpGtHardware::full_reset(bool after_hang) {
  if (!uncore_ || !fused_) [[unlikely]] return MemStatus::NotReady;
  XeLpEngine list[kMaxXeLpEngines];
  for (uint32_t i = 0; i < engine_count_; ++i) list[i] = engines_[i].engine;
  const MemStatus st = reset_full(*uncore_, ArrayView<const XeLpEngine>(list, engine_count_), after_hang, &reset_report_);
  gt_reset_since_load_ = true;   // the GDRST of 15.4 also resets the GuC (GuCHuC.md 15.3): a reload follows
  // Whatever the engines held is gone: their submissions are forgotten (7.3 starts them from a cleared status page).
  for (uint32_t i = 0; i < engine_count_; ++i) {
    if (engines_[i].execlist) (void)engines_[i].execlist->reset_csb();
    engines_[i].started = false;
  }
  return st;
}

MemStatus IntelXeLpGtHardware::sanitize() {
  // 15.5 step 4: reset-prepare every engine, GDRST, the resets ended (reset_full), then RPS back to its idle request. RPS is off at both
  // places 15.5 sanitises (suspend after step 3, resume before step 4), where IntelXeLpRps::enable starts from the minimum again.
  const MemStatus st = full_reset(false);
  if (rps_) (void)rps_->idle();
  return st;
}

// ---------------------------------------------------------------- 7.1 steps 7 to 10

MemStatus IntelXeLpGtHardware::setup_ggtt(bool restore) {
  if (!uncore_ || !fused_) [[unlikely]] return MemStatus::NotReady;
  if (restore) {
    if (!ggtt_ || !ggtt_->ready()) [[unlikely]] return MemStatus::NotReady;
    return ggtt_->restore();
  }
  if (!memory_probed_) {
    const MemStatus st = probe_local_memory();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // Every engine's objects and the GuC's memory live in the GGTT: a new GGTT drops them.
  drop_uc();
  for (uint32_t i = 0; i < engine_count_; ++i) {
    engines_[i].execlist.reset();
    engines_[i].status_page.release();
    engines_[i].started = false;
  }
  ggtt_.reset();
  if (!scratch_.valid() && !scratch_.allocate(*config_.allocator, kPage, kPage)) [[unlikely]] return MemStatus::OutOfMemory;
  scratch_.clean();
  ggtt_ = UniquePointer<intel_mem::IntelMemGgtt>::make(*config_.allocator, *config_.gtt, *uncore_, *tlb_, *config_.allocator);
  if (!ggtt_) [[unlikely]] return MemStatus::OutOfMemory;
  return ggtt_->initialize(ggtt_config(memory_, scratch_.bus(), false, false, false));
}

MemStatus IntelXeLpGtHardware::program_pat() {
  if (!uncore_ || !fused_) [[unlikely]] return MemStatus::NotReady;
  return intel_mem::IntelMemPat::program(*uncore_, mcr_.get());
}

MemStatus IntelXeLpGtHardware::apply_gt_workarounds() {
  if (!uncore_ || !mcr_) [[unlikely]] return MemStatus::NotReady;
  return intel_xelp::apply_gt_workarounds(*uncore_, *mcr_, identity_, topology_);
}

MemStatus IntelXeLpGtHardware::program_mocs() {
  if (!uncore_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus st = intel_xelp::program_mocs(*uncore_, mocs_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return verify_mocs(*uncore_, mocs_);
}

// 15.5 resume step 3, "PPGTT set-up". In execlist mode a page-table root is context state: every context image carries its PDP0, which
// the hardware loads at each switch, and the tables themselves are in system memory, which keeps its contents over S3. There is no
// register to write again; the kernel's address space is checked to be the one the default images point at.
MemStatus IntelXeLpGtHardware::restore_address_spaces() {
  if (!kernel_vm_) return MemStatus::Ok;   // nothing was built that points at a page table
  return kernel_vm_->root() != 0 ? MemStatus::Ok : MemStatus::Invalid;
}

// ---------------------------------------------------------------- 7.1 step 11 (section 8)

// The GuC object and its GGTT and forcewake adapters, released in the reverse order of their making (the GuC first: it holds GGTT blocks
// and the forcewake adapter).
void IntelXeLpGtHardware::drop_uc() {
  uc_.reset();
  uc_forcewake_.reset();
  uc_ggtt_.reset();
  guc_suspended_ = false;
  rps_by_slpc_ = false;
  rc6_guc_ = false;
}

MemStatus IntelXeLpGtHardware::ensure_kernel_vm() {
  if (kernel_vm_) return MemStatus::Ok;
  kernel_vm_ = UniquePointer<XeLpPpgtt>::make(*config_.allocator, identity_, *config_.allocator);
  if (!kernel_vm_) [[unlikely]] return MemStatus::OutOfMemory;
  const MemStatus st = kernel_vm_->initialize();
  if (st != MemStatus::Ok) [[unlikely]] kernel_vm_.reset();
  return st;
}

// The GuC object over the fused part's engines, its GGTT memory (the caller's IUcGgtt or the unit's own) and every well of the fused part.
MemStatus IntelXeLpGtHardware::first_load() {
  allocators::IAllocator& allocator = *config_.allocator;
  intel_uc::IUcGgtt* ggtt = config_.uc_ggtt;
  if (!ggtt) {
    uc_ggtt_ = UniquePointer<IntelXeLpUcGgtt>::make(allocator, *ggtt_, allocator);
    if (!uc_ggtt_) [[unlikely]] return MemStatus::OutOfMemory;
    ggtt = uc_ggtt_.get();
  }
  uc_forcewake_ = UniquePointer<IntelXeLpUcForcewake>::make(allocator, *forcewake_);
  if (!uc_forcewake_) [[unlikely]] {
    drop_uc();
    return MemStatus::OutOfMemory;
  }
  XeLpUcResources resources;
  resources.mmio = config_.registers;
  resources.time = config_.time;
  resources.allocator = &allocator;
  resources.ggtt = ggtt;
  resources.forcewake = uc_forcewake_.get();
  resources.firmware = config_.firmware;
  XeLpEngine list[kMaxXeLpEngines];
  for (uint32_t i = 0; i < engine_count_; ++i) list[i] = engines_[i].engine;
  uc_ = UniquePointer<IntelXeLpUc>::make(allocator, resources, static_cast<IXeLpUcHost&>(*this), identity_, topology_, ArrayView<const XeLpEngine>(list, engine_count_));
  if (!uc_) [[unlikely]] {
    drop_uc();
    return MemStatus::OutOfMemory;
  }
  return MemStatus::Ok;
}

// Section 8 per policy:
//   None (Tiger Lake, Rocket Lake, or execlists_only): nothing is loaded.
//   HucOnly (Alder Lake S): the GuC is loaded for the HuC; a missing or failing GuC leaves the GT on execlists without the HuC (Ok).
//   GucSubmission (DG1, Alder Lake P / N, Raptor Lake U/P): a missing file defers the bring-up (NotReady, DriverArchitecture.md 12), a
//   failed load fails the step (Invalid): the engines cannot be submitted to without the GuC.
// A GuC that still runs (steps 8 to 13 again after RC6 context loss, or after the full reset of 15.4, which resets the GuC as well) is
// reloaded through after_gt_reset(); a stopped one (suspend, unload) is started again. The golden images of the first load are kept and
// copied into the new ADS (uc_record_golden), so the contexts are not run again.
MemStatus IntelXeLpGtHardware::load_firmware(bool) {
  if (policy_ == GucPolicy::None) return MemStatus::Ok;
  if (!uncore_ || !fused_ || !forcewake_ || !ggtt_ || !ggtt_->ready()) [[unlikely]] return MemStatus::NotReady;
  if (!uc_) {
    const MemStatus st = first_load();
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  const XeLpUcState state = uc_->state() == XeLpUcState::Running ? uc_->after_gt_reset() : uc_->start();
  uc_load_state_ = state;
  gt_reset_since_load_ = false;
  guc_suspended_ = false;
  if (state == XeLpUcState::Running) return MemStatus::Ok;
  // The golden-context recording (uc_record_golden) may have started engines before the load failed: they are stopped again, so a
  // failed step 11 leaves no engine running (the bring-up's undo only stops what step 12 started).
  stop_engines();
  if (policy_ != GucPolicy::GucSubmission) {
    // The HuC is optional (section 8): the GT goes on without it, with the GuC released.
    uc_->stop();
    return MemStatus::Ok;
  }
  return state == XeLpUcState::Missing ? MemStatus::NotReady : MemStatus::Invalid;
}

void IntelXeLpGtHardware::unload_firmware() {
  if (uc_) uc_->stop();
  guc_suspended_ = false;
  rps_by_slpc_ = false;
  rc6_guc_ = false;
}

bool IntelXeLpGtHardware::firmware_in_use() const { return uc_ && uc_->state() == XeLpUcState::Running; }

// 15.5 suspend step 2. A GuC that does not answer the soft reset is gone all the same (Timeout is reported; the sanitise resets it).
MemStatus IntelXeLpGtHardware::suspend_firmware() {
  if (!firmware_in_use()) [[unlikely]] return MemStatus::NotReady;
  const intel_uc::UcGucError error = uc_->suspend();
  guc_suspended_ = true;
  return error == intel_uc::UcGucError::Ok ? MemStatus::Ok : MemStatus::Timeout;
}

// 15.5 resume: after suspend-to-idle the GuC is resumed from its soft reset. After S3 load_firmware() has already loaded it again, and
// there is nothing left to resume.
MemStatus IntelXeLpGtHardware::resume_firmware() {
  if (!uc_) [[unlikely]] return MemStatus::NotReady;
  if (!guc_suspended_) return MemStatus::Ok;
  guc_suspended_ = false;
  const XeLpUcState state = uc_->resume();
  uc_load_state_ = state;
  if (state == XeLpUcState::Running) return MemStatus::Ok;
  if (policy_ != GucPolicy::GucSubmission) {
    uc_->stop();
    return MemStatus::Ok;
  }
  return MemStatus::Invalid;
}

// GuCHuC.md 7.1 step 6.5, under GuC submission: one context per class, run through the GuC, its saved image kept as the class's
// default image (7.1 step 14) and copied into the ADS. A later load copies the kept images without running anything.
bool IntelXeLpGtHardware::uc_record_golden(IntelXeLpUc& uc, intel_uc::UcAds& ads) {
  if (ensure_kernel_vm() != MemStatus::Ok) [[unlikely]] return false;
  bool done[kXeLpClasses] = {};
  for (uint32_t i = 0; i < engine_count_; ++i) {
    EngineState& state = engines_[i];
    const uint32_t class_index = xelp_class_index(state.engine.engine_class);
    if (class_index >= kXeLpClasses || done[class_index]) continue;
    done[class_index] = true;
    if (!golden_[class_index] || !golden_[class_index]->valid()) {
      // The host's part of 7.3 for the engine (its status page holds the breadcrumb), then the run on logical instance 0 of the class.
      if (prepare_engine(state) != MemStatus::Ok) [[unlikely]] return false;
      if (start_engine_guc(*uncore_, mcr_.get(), identity_, state.engine, mocs_.uncached, state.status_page.ggtt(), nullptr,
                           &start_report_) != MemStatus::Ok) [[unlikely]]
        return false;
      state.started = true;
      XeLpDefaultContextReport& report = default_reports_[class_index];
      report = XeLpDefaultContextReport{};
      report.status = record_default_context(state, &report, &uc, 0);
      if (report.status != MemStatus::Ok) [[unlikely]] return false;
      report.recorded = true;
    }
    const uint8_t guc_class = xelp_guc_class(state.engine.engine_class);
    const ByteView target = ads.golden_context(guc_class);
    const ConstByteView image = golden_[class_index]->bytes();
    if (target.size() == 0 || image.size() < target.size()) [[unlikely]] return false;
    target.copy_from(image.first(target.size()));
    ads.golden_written(guc_class);
  }
  return true;
}

// GuCHuC.md 15.3 "GuC hang": the full reset of 15.4, unless the GT has just done one (after_gt_reset() follows the GT's own reset).
bool IntelXeLpGtHardware::uc_reset_gt() {
  if (gt_reset_since_load_) return true;
  return full_reset(true) == MemStatus::Ok;
}

// ---------------------------------------------------------------- 7.1 step 12

ArrayView<uint32_t> IntelXeLpGtHardware::preempt_dword(EngineState& state) const {
  if (!state.status_page.valid()) return ArrayView<uint32_t>();
  return state.status_page.dwords().subview(kPreemptDword, 1);
}

MemStatus IntelXeLpGtHardware::prepare_engine(EngineState& state) {
  if (!state.status_page.valid()) {
    const MemStatus st = state.status_page.allocate(*config_.allocator, *ggtt_, kPage);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (!state.execlist) {
    intel_mem::ExeclistConfig config;
    config.engine_class = state.engine.engine_class;
    config.instance = state.engine.instance;
    config.flavour = intel_mem::DriverFlavour::I915;
    config.status_page = state.status_page.dwords().first(1024);
    config.status_page_ggtt = state.status_page.ggtt();
    config.clean_status_page = true;
    state.execlist = UniquePointer<intel_mem::IntelMemExeclistEngine>::make(*config_.allocator, *uncore_, config);
    if (!state.execlist) [[unlikely]] return MemStatus::OutOfMemory;
  }
  // 7.3 step 5: a zeroed status page (also clears the preempt dword a stop before a reset left set).
  state.status_page.dwords().fill(0);
  state.status_page.memory().clean();
  return MemStatus::Ok;
}

MemStatus IntelXeLpGtHardware::start_engines() {
  if (!uncore_ || !fused_ || !interrupts_) [[unlikely]] return MemStatus::NotReady;
  if (!ggtt_ || !ggtt_->ready()) [[unlikely]] return MemStatus::NotReady;
  for (uint32_t i = 0; i < engine_count_; ++i) {
    EngineState& state = engines_[i];
    MemStatus st = prepare_engine(state);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    // Under GuC submission the GuC does the execlist steps (7.1 step 11); the host programs the rest of 7.3.
    st = guc_submission() ? start_engine_guc(*uncore_, mcr_.get(), identity_, state.engine, mocs_.uncached, state.status_page.ggtt(),
                                             &interrupts_->gt(), &start_report_)
                          : start_engine(*uncore_, mcr_.get(), identity_, state.engine, mocs_.uncached, *state.execlist, &interrupts_->gt(),
                                         &start_report_);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    state.started = true;
  }
  return MemStatus::Ok;
}

void IntelXeLpGtHardware::stop_engines() {
  if (!uncore_) [[unlikely]] return;
  for (uint32_t i = 0; i < engine_count_; ++i) {
    EngineState& state = engines_[i];
    if (!state.started) continue;
    state.started = false;
    if (guc_submission()) continue;   // the GuC's engines: its unload (GuCHuC.md 15.3) and the sanitise stop them
    // Best effort on the way down: a stop that times out leaves STOP_RING set all the same.
    (void)stop_engine(*uncore_, state.engine, preempt_dword(state));
  }
}

// ---------------------------------------------------------------- 7.1 step 14

MemStatus IntelXeLpGtHardware::record_default_context(EngineState& state, XeLpDefaultContextReport* report, IntelXeLpUc* guc,
                                                      uint8_t logical) {
  const EngineClass engine_class = state.engine.engine_class;
  const uint32_t class_index = xelp_class_index(engine_class);
  if (class_index >= kXeLpClasses || !state.started || !state.execlist || !state.status_page.valid() || !kernel_vm_) [[unlikely]]
    return MemStatus::BadArgument;
  allocators::IAllocator& allocator = *config_.allocator;
  intel_mem::ContextImageLayout layout;
  MemStatus st = intel_mem::context_image_layout(device_, engine_class, intel_mem::DriverFlavour::I915, &layout);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  IntelXeLpGpuBuffer image, ring;
  st = image.allocate(allocator, *ggtt_, layout.total_bytes);
  if (st == MemStatus::Ok) st = ring.allocate(allocator, *ggtt_, kDefaultRingBytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // A context with restore inhibit (10.2: the first image), on the kernel's address space.
  XeLpContextParams params;
  params.engine = state.engine;
  params.image_ggtt = image.ggtt();
  params.ring_ggtt = ring.ggtt();
  params.ring_size = kDefaultRingBytes;
  params.pml4 = kernel_vm_->root();
  intel_mem::ContextSetup setup;
  st = context_setup(identity_, params, &setup);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  intel_mem::IntelMemLogicalContext context(device_);
  st = context.create(setup, image.dwords().first(layout.total_bytes / 4));
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // Its ring: the context workarounds of 16.3 (the register values the image is to carry), padded to whole qwords (10.3: the tail is
  // qword aligned). A class without context workarounds runs one MI_NOOP pair: the hardware still restores and saves the context.
  XeLpWorkaroundList list;
  if (!context_workarounds(identity_, engine_class, state.engine.base, mocs_.uncached, &list)) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemCommandWriter writer(ring.dwords());
  const intel_mem::IntelMemCommands commands(device_);
  if (list.count() != 0) {
    st = emit_context_workarounds(writer, commands, list, state.engine.base);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  } else if (!guc && (!writer.emit(intel_mem::cmd::kMiNoop) || !writer.emit(intel_mem::cmd::kMiNoop))) [[unlikely]] {
    return MemStatus::NoSpace;
  }
  const MemStatus run = submit_and_wait(state, image, ring, context, writer, class_index + 1, default_context_timeout_us(engine_class), guc,
                                        logical, &report->waited_us);
  if (run != MemStatus::Ok) [[unlikely]] return run;
  return keep_default_image(state, image, context, report);
}

// The end of every context this object runs: the breadcrumb under GuC submission, the qword-aligned tail, the descriptor, then the run
// waited for (the GuC's run_once, or the execlist port and its CSB, 10.4).
MemStatus IntelXeLpGtHardware::submit_and_wait(EngineState& state, const IntelXeLpGpuBuffer& image, const IntelXeLpGpuBuffer& ring,
                                               intel_mem::IntelMemLogicalContext& context, intel_mem::IntelMemCommandWriter& writer, uint32_t tag,
                                               uint64_t timeout_us, IntelXeLpUc* guc, uint8_t logical, uint64_t* waited_us) {
  const intel_mem::IntelMemCommands commands(device_);
  // Under GuC submission the host sees no CSB: the context's last command writes the breadcrumb that run_once() waits for, into the
  // engine's status page (kSequenceDword).
  ArrayView<uint32_t> breadcrumb;
  if (guc) {
    breadcrumb = state.status_page.dwords().subview(kSequenceDword, 1);
    breadcrumb[0] = 0;
    state.status_page.memory().clean();
    const MemStatus st = commands.store_dword(writer, state.status_page.ggtt() + kSequenceDword * 4, tag);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (!writer.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  bool force_restore = false;
  MemStatus st = context.set_tail(static_cast<uint32_t>(writer.count() * 4), &force_restore);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint64_t descriptor = 0;
  st = context_descriptor(identity_, state.engine, image.ggtt(), tag, 1, force_restore, &descriptor);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  image.memory().clean();
  ring.memory().clean();

  if (guc) {
    XeLpUcRunReport run;
    st = guc->run_once(state.engine, logical, descriptor, breadcrumb, tag, timeout_us, &run);
    *waited_us = run.waited_us;
    return st;
  }

  // Submitted, then waited for on the CSB (10.4): the context must switch out complete.
  const intel_mem::ExeclistElement element{descriptor, tag};
  st = state.execlist->submit(ArrayView<const intel_mem::ExeclistElement>(&element, 1));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  driver::ITimeSource& time = *config_.time;
  const uint64_t start = time.now_us();
  bool switched_out = false, completed = false;
  MemStatus csb = MemStatus::Ok;
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, kPollUs, [&] {
    intel_mem::ExeclistEvent events[8];
    uint32_t count = 0;
    csb = state.execlist->process_csb(ArrayView<intel_mem::ExeclistEvent>(events, 8), &count);
    for (uint32_t i = 0; i < count; ++i) {
      if (events[i].kind == intel_mem::ExeclistEventKind::SwitchedOut && events[i].tag == tag) {
        switched_out = true;
        completed = events[i].completed;
      }
    }
    return switched_out || csb != MemStatus::Ok;
  });
  *waited_us = time.now_us() - start;
  if (csb != MemStatus::Ok) [[unlikely]] return csb;
  if (!done || !switched_out) [[unlikely]] {
    // Hung: the engine is stopped (Gt's undo stops the rest) and the submission forgotten.
    (void)stop_engine(*uncore_, state.engine, preempt_dword(state));
    (void)state.execlist->reset_csb();
    return MemStatus::Timeout;
  }
  if (!completed) [[unlikely]] return MemStatus::Invalid;   // switched out by something other than completion
  return MemStatus::Ok;
}

// The hardware's saved image: checked against 10.2, then kept as the class's template.
MemStatus IntelXeLpGtHardware::keep_default_image(EngineState& state, const IntelXeLpGpuBuffer& image, intel_mem::IntelMemLogicalContext& context,
                                                  XeLpDefaultContextReport* report) {
  allocators::IAllocator& allocator = *config_.allocator;
  const uint32_t class_index = xelp_class_index(state.engine.engine_class);
  image.memory().invalidate();
  report->check = check_register_state(state.engine, context.register_state(), true);
  if (report->check.result != XeLpImageCheck::Ok) [[unlikely]] return MemStatus::Invalid;
  UniquePointer<intel_mem::IntelMemGoldenContext> golden = UniquePointer<intel_mem::IntelMemGoldenContext>::make(allocator, allocator);
  if (!golden) [[unlikely]] return MemStatus::OutOfMemory;
  if (const MemStatus st = golden->capture(context); st != MemStatus::Ok) [[unlikely]] return st;
  golden_[class_index] = util::move(golden);
  return MemStatus::Ok;
}

MemStatus IntelXeLpGtHardware::record_default_contexts() {
  if (!uncore_ || !fused_ || !ggtt_ || !ggtt_->ready()) [[unlikely]] return MemStatus::NotReady;
  if (const MemStatus st = ensure_kernel_vm(); st != MemStatus::Ok) [[unlikely]] return st;
  // Under GuC submission the images were recorded inside the GuC load (step 11, uc_record_golden); a class still without one is run
  // through the GuC here.
  IntelXeLpUc* guc = guc_submission() ? uc_.get() : nullptr;
  bool done[kXeLpClasses] = {};
  for (uint32_t i = 0; i < engine_count_; ++i) {
    EngineState& state = engines_[i];
    const uint32_t class_index = xelp_class_index(state.engine.engine_class);
    if (class_index >= kXeLpClasses || done[class_index]) continue;   // one image per class: the first engine of the class
    done[class_index] = true;
    if (guc && golden_[class_index] && golden_[class_index]->valid()) continue;
    XeLpDefaultContextReport& report = default_reports_[class_index];
    report = XeLpDefaultContextReport{};
    const MemStatus st = record_default_context(state, &report, guc, 0);
    report.status = st;
    if (st != MemStatus::Ok) [[unlikely]] return st;
    report.recorded = true;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- the kernel's own batches

MemStatus IntelXeLpGtHardware::run_kernel_batch(EngineClass engine_class, ArrayView<const uint32_t> batch, uint64_t timeout_us) {
  const uint32_t class_index = xelp_class_index(engine_class);
  if (class_index >= kXeLpClasses || batch.size() == 0 || batch.size() > kKernelBatchMaxDwords || timeout_us == 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (!uncore_ || !ggtt_ || !ggtt_->ready() || !kernel_vm_ || wedged_) [[unlikely]] return MemStatus::NotReady;
  EngineState* state = nullptr;
  for (uint32_t i = 0; i < engine_count_ && !state; ++i) {
    if (engines_[i].engine.engine_class == engine_class && engines_[i].started) state = &engines_[i];
  }
  if (!state || !state->status_page.valid()) [[unlikely]] return MemStatus::NotReady;
  IntelXeLpUc* guc = guc_submission() ? uc_.get() : nullptr;
  if (!guc && !state->execlist) [[unlikely]] return MemStatus::NotReady;
  // The context starts from the class's default image (10.2: only the first image is restore-inhibited).
  const UniquePointer<intel_mem::IntelMemGoldenContext>& golden = golden_[class_index];
  if (!golden || !golden->valid()) [[unlikely]] return MemStatus::NotReady;

  allocators::IAllocator& allocator = *config_.allocator;
  intel_mem::ContextImageLayout layout;
  MemStatus st = intel_mem::context_image_layout(device_, engine_class, intel_mem::DriverFlavour::I915, &layout);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The batch with an MI_BATCH_BUFFER_END pair after it, whatever the caller's batch ends in, so the engine never runs past it.
  const uint64_t batch_bytes = (uint64_t{batch.size()} + 2) * 4;
  IntelXeLpGpuBuffer image, ring, commands_buffer;
  st = image.allocate(allocator, *ggtt_, layout.total_bytes);
  if (st == MemStatus::Ok) st = ring.allocate(allocator, *ggtt_, kDefaultRingBytes);
  if (st == MemStatus::Ok) st = commands_buffer.allocate(allocator, *ggtt_, batch_bytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  ArrayView<uint32_t> copy = commands_buffer.dwords();
  if (!copy.copy_from(batch)) [[unlikely]] return MemStatus::NoSpace;
  copy[batch.size()] = intel_mem::cmd::kMiBatchBufferEnd;
  copy[batch.size() + 1] = intel_mem::cmd::kMiNoop;
  commands_buffer.memory().clean();

  XeLpContextParams params;
  params.engine = state->engine;
  params.image_ggtt = image.ggtt();
  params.ring_ggtt = ring.ggtt();
  params.ring_size = kDefaultRingBytes;
  params.pml4 = kernel_vm_->root();
  intel_mem::ContextSetup setup;
  st = context_setup(identity_, params, &setup);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  intel_mem::IntelMemLogicalContext context(device_);
  st = context.create_from_golden(setup, image.dwords().first(layout.total_bytes / 4), golden->bytes());
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // The ring starts the batch as a privileged (secure, GGTT) batch: the kernel's commands (MI_SET_APPID, CRYPTO_KEY_EXCHANGE) are
  // privileged ones.
  intel_mem::IntelMemCommandWriter writer(ring.dwords());
  const intel_mem::IntelMemCommands commands(device_);
  st = commands.batch_buffer_start(writer, commands_buffer.ggtt(), intel_mem::BatchMode::Privileged);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint64_t waited = 0;
  st = submit_and_wait(*state, image, ring, context, writer, kKernelBatchTag, timeout_us, guc, 0, &waited);
  if (st == MemStatus::Timeout) [[unlikely]] {
    // The engine was stopped with the batch outstanding (or the GuC gave up on it): the GT needs the reset of 15.4.
    __atomic_store_n(&reset_wanted_, 1u, __ATOMIC_RELEASE);
  }
  return st;
}

ConstByteView IntelXeLpGtHardware::default_image(EngineClass engine_class) const {
  const uint32_t i = xelp_class_index(engine_class);
  if (i >= kXeLpClasses || !golden_[i] || !golden_[i]->valid()) return ConstByteView();
  return golden_[i]->bytes();
}

// ---------------------------------------------------------------- 7.1 step 15

MemStatus IntelXeLpGtHardware::enable_rc6() {
  if (!uncore_ || !rc6_) [[unlikely]] return MemStatus::NotReady;
  // 15.2: with GuC RC (GuC submission, SLPC running) the host sets only RC_CONTROL bit 18 and the GuC runs RC6.
  rc6_guc_ = uc_ && uc_->guc_controls_rc6();
  return intel_xelp::enable_rc6(*uncore_, *rc6_, rc6_guc_);
}

MemStatus IntelXeLpGtHardware::enable_rps() {
  if (!uncore_ || !interrupts_) [[unlikely]] return MemStatus::NotReady;
  // 15.3: the GuC's SLPC replaces the host's RPS.
  rps_by_slpc_ = uc_ && uc_->slpc_running();
  if (rps_by_slpc_) return MemStatus::Ok;
  if (!rps_) {
    intel_mem::GtClock clock;
    MemStatus st = timestamp_clock(*uncore_, &clock);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    rps_ = UniquePointer<IntelXeLpRps>::make(*config_.allocator, *uncore_, pcode_.get(), &interrupts_->gt(), identity_, clock, false);
    if (!rps_) [[unlikely]] return MemStatus::OutOfMemory;
    st = rps_->read_limits();
    if (st == MemStatus::Ok) {
      st = rps_->program_ring_table();
      if (st == MemStatus::Unsupported) st = MemStatus::Ok;   // DG1: no ring table (15.3)
    }
    if (st != MemStatus::Ok) [[unlikely]] {
      rps_.reset();
      return st;
    }
  }
  return rps_->enable();
}

MemStatus IntelXeLpGtHardware::disable_rps() {
  if (!rps_) return MemStatus::Ok;   // never enabled
  return rps_->disable();
}

// ---------------------------------------------------------------- 15.5

bool IntelXeLpGtHardware::engine_idle(EngineState& state) {
  if (!state.started || !state.execlist) return true;
  intel_mem::ExeclistEvent events[16];
  uint32_t count = 0;
  if (state.execlist->process_csb(ArrayView<intel_mem::ExeclistEvent>(events, 16), &count) != MemStatus::Ok) [[unlikely]] return false;
  intel_mem::ExeclistElement inflight[2];
  return !state.execlist->pending() && state.execlist->inflight(ArrayView<intel_mem::ExeclistElement>(inflight, 2)) == 0;
}

bool IntelXeLpGtHardware::wait_idle(uint64_t timeout_us) {
  return driver::IRegisterSpace::poll(*config_.time, timeout_us, kPollUs, [&] {
    bool idle = true;
    for (uint32_t i = 0; i < engine_count_; ++i) idle = engine_idle(engines_[i]) && idle;
    return idle;
  });
}

void IntelXeLpGtHardware::wedge() {
  // 15.5 step 1: what is outstanding fails; the engines forget their submissions (the reset that follows clears the hardware).
  wedged_ = true;
  for (uint32_t i = 0; i < engine_count_; ++i)
    if (engines_[i].execlist) (void)engines_[i].execlist->reset_csb();
}

// 15.5 (DG1): local memory does not survive S3. Every object this GT places is in system memory (see the header), so nothing of the
// driver's is in local memory to evict.
MemStatus IntelXeLpGtHardware::save_local_memory() { return MemStatus::Ok; }

}  // namespace hardware::intel_xelp
