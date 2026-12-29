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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklDiagnostics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPci.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;
namespace uc = intel_uc;

// ---------------------------------------------------------------- platform and files

SklUcFiles skl_uc_files(const IntelSklIdentity& identity) {
  // Section 8: Coffee Lake uses the kbl files; Comet Lake its own cml files from revision 5 on, the kbl files below.
  switch (identity.platform) {
    case intel_mem::Platform::Skylake: return {"i915/skl_guc_70.1.1.bin", "i915/skl_huc_2.0.0.bin"};
    case intel_mem::Platform::Broxton: return {"i915/bxt_guc_70.1.1.bin", "i915/bxt_huc_2.0.0.bin"};
    case intel_mem::Platform::Geminilake: return {"i915/glk_guc_70.1.1.bin", "i915/glk_huc_4.0.0.bin"};
    case intel_mem::Platform::CometLake:
      if (identity.revision >= 5) return {"i915/cml_guc_70.1.1.bin", "i915/cml_huc_4.0.0.bin"};
      return {"i915/kbl_guc_70.1.1.bin", "i915/kbl_huc_4.0.0.bin"};
    case intel_mem::Platform::KabyLake:
    case intel_mem::Platform::CoffeeLake: return {"i915/kbl_guc_70.1.1.bin", "i915/kbl_huc_4.0.0.bin"};
    default: break;
  }
  return {};
}

namespace {

// The GuCHuC unit's steppings are (letter - 'A') << 4 | digit; anything this unit does not name sorts after every real one.
uint8_t uc_stepping_of(Stepping stepping) {
  switch (stepping) {
    case Stepping::A0: return 0x00;
    case Stepping::B0: return 0x10;
    case Stepping::C0: return 0x20;
    case Stepping::D0: return 0x30;
    case Stepping::D1: return 0x31;
    case Stepping::E0: return 0x40;
    case Stepping::F0: return 0x50;
    case Stepping::G0: return 0x60;
    case Stepping::H0: return 0x70;
    case Stepping::I1: return 0x81;
    case Stepping::J0: return 0x90;
    case Stepping::None:
    case Stepping::Future: break;
  }
  return uc::kSteppingUnknown;
}

uint8_t guc_class_of(intel_mem::EngineClass engine_class) {
  switch (engine_class) {
    case intel_mem::EngineClass::Render: return uc::kUcClassRender;
    case intel_mem::EngineClass::Video: return uc::kUcClassVideoDecode;
    case intel_mem::EngineClass::VideoEnhance: return uc::kUcClassVideoEnhance;
    case intel_mem::EngineClass::Copy: return uc::kUcClassCopy;
    case intel_mem::EngineClass::Other:
    case intel_mem::EngineClass::Compute: break;
  }
  return uc::kUcClassOther;
}

constexpr uint32_t kPage = 4096;

}  // namespace

uc::UcPlatform make_skl_uc_platform(const IntelSklIdentity& identity) {
  uc::UcPlatform p;
  switch (identity.platform) {
    case intel_mem::Platform::Skylake: p.platform = uc::UcPlatformId::Skylake; break;
    case intel_mem::Platform::Broxton: p.platform = uc::UcPlatformId::Broxton; break;
    case intel_mem::Platform::KabyLake: p.platform = uc::UcPlatformId::KabyLake; break;
    case intel_mem::Platform::Geminilake: p.platform = uc::UcPlatformId::GeminiLake; break;
    case intel_mem::Platform::CoffeeLake: p.platform = uc::UcPlatformId::CoffeeLake; break;
    case intel_mem::Platform::CometLake: p.platform = uc::UcPlatformId::CometLake; break;
    default: p.platform = uc::UcPlatformId::Skylake; break;   // (identify() never yields another platform)
  }
  p.graphics_ip = 900;   // graphics version 9 on every part of the family; the media IP equals it before Meteor Lake
  p.media_ip = 900;
  p.graphics_stepping = uc_stepping_of(identity.stepping);
  p.media_stepping = p.graphics_stepping;
  p.pci_device = identity.device_id;
  p.pci_revision = identity.revision;
  p.media_gt = false;
  p.discrete = false;
  p.has_render = true;
  p.compute_engines = 0;   // no compute engines before Gen12.5
  return p;
}

uint64_t skl_guc_ggtt_floor(const IntelSklIdentity& identity) {
  const uint64_t floor = uc::uc_guc_ggtt_floor(make_skl_uc_platform(identity));
  return floor > guc::kWopcmBytes ? floor : guc::kWopcmBytes;
}

uint32_t skl_golden_image_bytes(const IntelSklIdentity& identity, Engine engine) {
  return (context_pages(identity, engine) - kContextGuardPages) * kPage;   // (the guard page is not part of the image)
}

const char* skl_uc_state_name(SklUcState state) {
  switch (state) {
    case SklUcState::Off: return "off";
    case SklUcState::Running: return "running";
    case SklUcState::Missing: return "firmware missing";
    case SklUcState::Failed: return "failed";
  }
  return "?";
}

// ---------------------------------------------------------------- GGTT memory

IntelSklUcGgtt::~IntelSklUcGgtt() {
  kernel::ScopedMutex lock(mutex_);
  for (Slot& s : slots_) {
    if (s.live) free_slot(s);
  }
}

// The entries go back to scratch before the memory does, so a late GuC access cannot reach reused memory.
void IntelSklUcGgtt::free_slot(Slot& slot) {
  (void)ggtt_.unbind(slot.ggtt, slot.memory.size());   // best effort: the device may be gone
  (void)ggtt_.release(slot.ggtt);
  slot.memory.release();
  slot.ggtt = 0;
  slot.live = false;
}

bool IntelSklUcGgtt::allocate(uint64_t bytes, uc::UcMemoryPlace place, uc::UcGgttBlock* out) {
  // Integrated: no device-local memory (system memory serves both kinds). Stolen memory is only asked for the GSC's load buffer, which
  // Gen9 does not have.
  if (out == nullptr || bytes == 0 || place == uc::UcMemoryPlace::Stolen || bytes > guc::kGgttTop) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  Slot* slot = nullptr;
  uint32_t index = 0;
  for (; index < kBlocks; ++index) {
    if (!slots_[index].live) {
      slot = &slots_[index];
      break;
    }
  }
  if (slot == nullptr) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kPage - 1) & ~uint64_t{kPage - 1};
  // Section 4: every address the GT is given lies below 2^39. The zeroes reach memory before the GuC can read them.
  if (!slot->memory.allocate(allocator_, rounded, kPage) || !dma_reachable(slot->memory.bus(), slot->memory.size())) [[unlikely]] {
    slot->memory.release();
    return false;
  }
  slot->memory.view().fill(0);
  slot->memory.clean();
  intel_mem::GgttPlacement placement;
  placement.guc = true;   // 8: at or above the WOPCM, below 0xFEE00000
  placement.cache = intel_mem::CacheLevel::Cached;
  uint64_t address = 0;
  if (ggtt_.allocate(slot->memory.size(), placement, &address) != MemStatus::Ok) [[unlikely]] {
    slot->memory.release();
    return false;
  }
  if (ggtt_.bind_contiguous(address, slot->memory.bus(), slot->memory.size(), intel_mem::CacheLevel::Cached) != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_.release(address);   // never bound: nothing to point back at scratch
    slot->memory.release();
    return false;
  }
  slot->ggtt = address;
  slot->live = true;
  out->cpu = slot->memory.view();
  out->ggtt = address;
  out->cookie = index + 1;
  return true;
}

void IntelSklUcGgtt::release(const uc::UcGgttBlock& block) {
  kernel::ScopedMutex lock(mutex_);
  if (block.cookie == 0 || block.cookie > kBlocks) [[unlikely]] return;
  Slot& s = slots_[block.cookie - 1];
  if (!s.live || s.ggtt != block.ggtt) [[unlikely]] return;
  free_slot(s);
}

uint32_t IntelSklUcGgtt::live() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Slot& s : slots_) n += s.live;
  return n;
}

// ---------------------------------------------------------------- forcewake

bool IntelSklUcForcewake::get_all() {
  const intel_mem::DomainMask mask = forcewake_.domains();
  if (mask == 0) return true;
  return forcewake_.get(mask) == intel_mem::ForcewakeStatus::Ok;
}

void IntelSklUcForcewake::put_all() {
  const intel_mem::DomainMask mask = forcewake_.domains();
  if (mask != 0) forcewake_.put(mask);
}

// ---------------------------------------------------------------- the GuC

IntelSklUc::IntelSklUc(const IntelSklUcResources& resources, IIntelSklUcHost& host, const IntelSklIdentity& identity,
                       const IntelSklTopology& topology, const IntelSklUcOptions& options)
    : resources_(resources), host_(host), identity_(identity), topology_(topology), options_(options),
      platform_(make_skl_uc_platform(identity)) {
  if (options_.attempts == 0) options_.attempts = 1;
  if (options_.attempts > guc::kUploadAttempts) options_.attempts = guc::kUploadAttempts;
  build_engine_list();
}

ArrayView<const uc::UcMmioReg> IntelSklUc::engine_registers(Engine engine) const {
  const uint32_t index = static_cast<uint32_t>(engine);
  if (index >= kEngineCount || (topology_.engines & engine_bit(engine)) == 0) return ArrayView<const uc::UcMmioReg>();
  return ArrayView<const uc::UcMmioReg>(registers_[index], register_count_[index]);
}

// GuCHuC.md 8.4: per engine, every register the unit's tables program for it: the 16.3 list of the engine (masked registers flagged,
// steered ones with the default steering of 6.3, the first enabled slice and subslice) and its twelve FORCE_TO_NONPRIV slots (16.4). The
// GuCHuC unit adds RING_HWS_PGA and RING_IMR itself. The GT-wide lists of 16.1 and 16.5 are not lost in an engine reset and stay out.
void IntelSklUc::build_engine_list() {
  engine_count_ = 0;
  uint8_t logical[uc::kUcEngineClasses] = {};
  const uint32_t steering = uc::uc_reg_steering(topology_.first_slice(), topology_.first_subslice());
  for (uint32_t i = 0; i < kEngineCount; ++i) {
    const Engine engine = static_cast<Engine>(i);
    register_count_[i] = 0;
    if ((topology_.engines & engine_bit(engine)) == 0) continue;
    const EngineInfo& info = engine_info(engine);
    uc::UcAdsEngine& e = engines_[engine_count_];
    e = uc::UcAdsEngine();
    e.guc_class = guc_class_of(info.engine_class);
    e.physical = info.instance;
    e.logical = logical[e.guc_class]++;   // the position among the present engines of the class (a fused-off VCS1 leaves VCS0 logical 0)
    e.mmio_base = info.base;
    uint32_t& count = register_count_[i];
    IntelSklWaList list;
    engine_workarounds(identity_, engine, list);
    for (uint32_t n = 0; n < list.size() && count < kMaxEngineRegisters; ++n) {
      const WaEntry& entry = list[n];
      uint32_t flags = entry.kind == WaKind::Masked ? uc::kUcRegMasked : 0;
      if (steered_register(entry.reg)) flags |= steering;
      registers_[i][count++] = uc::UcMmioReg{entry.reg, flags};
    }
    for (uint32_t slot = 0; slot < kNonPrivSlots && count < kMaxEngineRegisters; ++slot)
      registers_[i][count++] = uc::UcMmioReg{info.base + wa::kForceToNonPriv + 4 * slot, 0};
    e.registers = ArrayView<const uc::UcMmioReg>(registers_[i], count);
    engine_of_[engine_count_] = engine;
    ++engine_count_;
  }
}

bool IntelSklUc::retryable(uc::UcGucError error) const {
  // 8: the upload may fail spuriously (a header-valid or boot-hash flag not set on the first try, 15.9). Missing or bad files, memory,
  // the WOPCM layout and the owner's own failures fail the same way every time.
  if (error != uc::UcGucError::Hardware) return false;
  const uc::UcGucStep step = guc_->failure().step;
  return step == uc::UcGucStep::MinimalBoot || step == uc::UcGucStep::Boot;
}

SklUcState IntelSklUc::settle(uc::UcGucError error) {
  failure_ = guc_->failure();
  // The HuC's state as the attempt left it (Gen9 has no GSC: the GuC's authentication is the whole of it, GuCHuC.md 7.5).
  uc::UcHucUserStatus huc = uc::uc_huc_user_status(guc_->huc_firmware().state(), uc::UcFetchResult::NotSelected, uc::UcHucAuthScheme::Guc, false);
  // A GuC that did not come up takes the HuC with it: a HuC that was only waiting for it reports the load failure.
  if (error != uc::UcGucError::Ok && huc == uc::UcHucUserStatus::NotLoaded) [[unlikely]] huc = uc::UcHucUserStatus::LoadFailed;
  if (error == uc::UcGucError::OutOfMemory) [[unlikely]] huc = uc::UcHucUserStatus::NoMemory;
  if (!options_.huc) huc = uc::UcHucUserStatus::Disabled;
  __atomic_store_n(&huc_user_, static_cast<uint8_t>(huc), __ATOMIC_RELEASE);
  if (error == uc::UcGucError::Ok) {
    set_state(SklUcState::Running);
    return SklUcState::Running;
  }
  const bool missing = error == uc::UcGucError::NotSupported || error == uc::UcGucError::FirmwareMissing;
  // The GT runs on execlists without the GuC: nothing of the attempt is kept (the GuC is left soft-reset where it answers).
  guc_->unload();
  guc_.reset();
  const SklUcState state = missing ? SklUcState::Missing : SklUcState::Failed;
  set_state(state);
  return state;
}

SklUcState IntelSklUc::start() {
  if (state() == SklUcState::Running) return SklUcState::Running;
  if (!resources_.mmio || !resources_.time || !resources_.allocator || !resources_.ggtt || !resources_.forcewake || !options_.load)
      [[unlikely]] {
    set_state(SklUcState::Off);
    return SklUcState::Off;
  }
  failure_ = uc::UcGucFailure();
  attempts_ = 0;
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&huc_user_, static_cast<uint8_t>(uc::UcHucUserStatus::Disabled), __ATOMIC_RELEASE);
  if (!resources_.firmware) [[unlikely]] {
    // No source at all: say which files are missing without touching the hardware.
    failure_.step = uc::UcGucStep::Fetch;
    failure_.fetch = uc::UcFetchResult::Missing;
    const uc::UcHucUserStatus huc = options_.huc ? uc::UcHucUserStatus::Missing : uc::UcHucUserStatus::Disabled;
    __atomic_store_n(&huc_user_, static_cast<uint8_t>(huc), __ATOMIC_RELEASE);
    set_state(SklUcState::Missing);
    return SklUcState::Missing;
  }
  uc::UcGucResources r;
  r.gt = resources_.mmio;
  r.time = resources_.time;
  r.allocator = resources_.allocator;
  r.ggtt = resources_.ggtt;
  r.forcewake = resources_.forcewake;
  r.firmware = resources_.firmware;
  uc::UcGucOptions o;
  o.disable_huc = !options_.huc;
  o.disable_gsc = true;            // no GSC on Gen9
  o.log = options_.log;
  o.log_level = options_.log_level;
  o.slpc = false;                  // 15.3: the host runs RPS (SLPC needs the fused limits of Gen12 and later)
  o.engine_activity = false;       // xe's interface only
  guc_.emplace(r, static_cast<uc::IUcGucOwner&>(*this), platform_, o);
  // 8: up to three attempts, the GuC reset at the start of each (UcGuc boots from GDRST every time). init() may be called again after a
  // failure because nothing was loaded yet; the WOPCM registers, locked by the first attempt, are then taken as they are (8 step 1).
  uc::UcGucError error = uc::UcGucError::Ok;
  for (attempts_ = 1;; ++attempts_) {
    error = guc_->init();
    if (error == uc::UcGucError::Ok || attempts_ >= options_.attempts || !retryable(error)) break;
  }
  return settle(error);
}

void IntelSklUc::stop() {
  if (guc_.has_value()) {
    guc_->unload();
    guc_.reset();
  }
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  set_state(SklUcState::Off);
}

void IntelSklUc::suspend() {
  if (!guc_.has_value() || state() != SklUcState::Running) return;
  (void)guc_->suspend();   // Transport: the GuC did not answer; it is reloaded from reset either way
}

SklUcState IntelSklUc::resume() {
  if (!guc_.has_value()) return state();
  ++reloads_;
  uc::UcGucError error = uc::UcGucError::Ok;
  for (attempts_ = 1;; ++attempts_) {
    error = guc_->resume();
    if (error == uc::UcGucError::Ok || attempts_ >= options_.attempts || !retryable(error)) break;
  }
  return settle(error);
}

SklUcState IntelSklUc::after_gt_reset() {
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  if (!guc_.has_value()) return state();
  in_gt_reset_ = true;
  ++reloads_;
  uc::UcGucError error = uc::UcGucError::Ok;
  for (attempts_ = 1;; ++attempts_) {
    error = guc_->recover();
    if (error == uc::UcGucError::Ok || attempts_ >= options_.attempts || !retryable(error)) break;
  }
  in_gt_reset_ = false;
  return settle(error);
}

void IntelSklUc::interrupt(uint16_t vector) {
  if (!guc_.has_value() || vector == 0) return;
  guc_->handle_interrupt(vector);
}

void IntelSklUc::poll(bool interrupts_delivered) {
  if (!guc_.has_value() || state() != SklUcState::Running) return;
  guc_->poll_scratch();
  // Without a message interrupt nothing else drains the G2H ring (the CT requests wait on their own replies).
  if (!interrupts_delivered) guc_->handle_interrupt(guc::kInterruptVector);
}

void IntelSklUc::service() {
  if (!guc_.has_value() || state() != SklUcState::Running) return;
  if (__atomic_exchange_n(&log_pending_, 0u, __ATOMIC_ACQ_REL) == 0) return;
  (void)guc_->log().flush(&guc_->ct(), this);   // NothingToDo or a transport error: the GuC asks again
}

uc::UcFirmwareState IntelSklUc::huc_state() const {
  return guc_.has_value() ? guc_->huc_firmware().state() : uc::UcFirmwareState::NotSupported;
}

int32_t IntelSklUc::huc_user_status() const {
  return uc::uc_huc_user_status_value(static_cast<uc::UcHucUserStatus>(__atomic_load_n(&huc_user_, __ATOMIC_ACQUIRE)));
}

bool IntelSklUc::huc_authenticated() {
  if (!guc_.has_value() || state() != SklUcState::Running || guc_->phase() != uc::UcGucPhase::Running) return false;
  const uint32_t value = resources_.mmio->read32(guc::kHucStatus2);
  return value != 0xFFFFFFFFu && (value & guc::kHucVerified) != 0;
}

// ---------------------------------------------------------------- IUcGucOwner

bool IntelSklUc::discover(ConstByteView, uc::UcGucGtDescription* out) {
  // Gen9 has no hardware configuration table (GuCHuC.md 8.9): the topology of 3.2 is the description.
  if (engine_count_ == 0 || out == nullptr) [[unlikely]] return false;
  out->ads.engines = ArrayView<const uc::UcAdsEngine>(engines_, engine_count_);
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const uint8_t cls = engines_[i].guc_class;
    if (out->ads.golden[cls].context_bytes != 0) continue;   // one image per class
    out->ads.golden[cls] = uc::UcAdsGolden{skl_golden_image_bytes(identity_, engine_of_[i]), kSklRegisterStateBytes};
  }
  out->fill.slice_count = static_cast<uint32_t>(__builtin_popcount(topology_.slice_mask));
  // 8.4 gives no SFC rule for Gen9 (the GuCHuC unit answers 0); the Media companion's one SFC is reached through VCS0 and VECS0 alone.
  uint32_t vdbox = 0;
  if (topology_.engines & engine_bit(Engine::Vcs0)) vdbox |= 1u;
  if (topology_.engines & engine_bit(Engine::Vcs1)) vdbox |= 2u;
  out->fill.vdbox_sfc_mask = uc::uc_vdbox_sfc_mask(platform_, vdbox, 0);
  out->opt_in.exposed_compute_engines = 0;
  return true;
}

bool IntelSklUc::record_golden_contexts(uc::UcAds& ads) {
  bool done[uc::kUcEngineClasses] = {};
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const uint8_t cls = engines_[i].guc_class;
    if (done[cls]) continue;
    const ByteView image = ads.golden_context(cls);
    if (image.empty()) continue;
    // The ADS slot is the class's image rounded to pages; the GT copies exactly its image size.
    const uint32_t bytes = skl_golden_image_bytes(identity_, engine_of_[i]);
    ByteView target;
    if (!image.try_subview(0, bytes, &target)) [[unlikely]] return false;
    if (!host_.uc_default_image(engine_of_[i], target)) [[unlikely]] return false;
    ads.golden_written(cls);
    done[cls] = true;
  }
  return true;
}

bool IntelSklUc::reset_gt() {
  // Only after_gt_reset() calls recover(), after the GT ran its full reset (and re-initialised itself). Any other caller would want a GT
  // reset done under the GT's life-cycle, which this object cannot run: refuse.
  return in_gt_reset_;
}

void IntelSklUc::guc_restarted() {
  // Execlist submission: no context is registered with the GuC, so nothing is re-registered.
}

void IntelSklUc::reset_requested(uc::UcGucResetCause) {
  __atomic_add_fetch(&resets_asked_, 1u, __ATOMIC_RELAXED);
  if (__atomic_exchange_n(&reset_pending_, 1u, __ATOMIC_ACQ_REL) == 0) host_.uc_reset_wanted();
}

void IntelSklUc::on_guc_event(uint16_t, uint32_t, ArrayView<const uint32_t>) {
  // Submission, TLB and page-fault events belong to GuC submission, which Gen9 does not use (15.9): counted and dropped.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

void IntelSklUc::on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) {
  // The unit sends no fast requests of its own; the GuCHuC unit's are counted.
  __atomic_add_fetch(&refused_requests_, 1u, __ATOMIC_RELAXED);
}

void IntelSklUc::log_work_ready() {
  if (__atomic_exchange_n(&log_pending_, 1u, __ATOMIC_ACQ_REL) == 0) host_.uc_work_wanted();
}

void IntelSklUc::gsc_load_ready() {
  // Gen9 has no GSC (the file table selects none); counted if a GuC ever says otherwise.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

void IntelSklUc::on_log_data(uc::UcLogSection, ConstByteView first, ConstByteView second, bool) {
  // No log consumer exists in the kernel yet: the bytes are counted and the GuC's buffer handed back.
  __atomic_add_fetch(&log_bytes_, first.size() + second.size(), __ATOMIC_RELAXED);
}

}  // namespace hardware::intel_skl
