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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;
namespace uc = intel_uc;

// ---------------------------------------------------------------- platform

uc::UcPlatform make_icl_uc_platform(const IclDevice& device) {
  uc::UcPlatform p;
  switch (device.platform()) {
    case IclPlatform::IceLake: p.platform = uc::UcPlatformId::IceLake; break;
    case IclPlatform::ElkhartLake: p.platform = uc::UcPlatformId::ElkhartLake; break;
    case IclPlatform::JasperLake: p.platform = uc::UcPlatformId::JasperLake; break;
  }
  p.graphics_ip = 1100;   // graphics version 11.0; the media IP equals it before Meteor Lake
  p.media_ip = 1100;
  // The GuCHuC unit's steppings are (letter - 'A') << 4 | digit, unknown sorting after every real one.
  uint8_t stepping = uc::kSteppingUnknown;
  switch (device.stepping) {
    case Stepping::A0: stepping = uc::kSteppingA0; break;
    case Stepping::B0: stepping = uc::kSteppingB0; break;
    case Stepping::D0: stepping = 0x30; break;
    case Stepping::PreProduction:
    case Stepping::Unknown: break;
  }
  p.graphics_stepping = stepping;
  p.media_stepping = stepping;
  p.pci_device = device.id->device_id;
  p.pci_revision = device.revision;
  p.media_gt = false;
  p.discrete = false;
  p.has_render = true;
  p.compute_engines = 0;   // Gen11 has no compute engines (13)
  return p;
}

uint64_t icl_guc_ggtt_floor(const IclDevice& device) {
  const uint64_t floor = uc::uc_guc_ggtt_floor(make_icl_uc_platform(device));
  return floor > kWopcmBytes ? floor : kWopcmBytes;
}

const char* uc_state_name(IclUcState state) {
  switch (state) {
    case IclUcState::Off: return "off";
    case IclUcState::Running: return "running";
    case IclUcState::Missing: return "firmware missing";
    case IclUcState::Failed: return "failed";
  }
  return "?";
}

// ---------------------------------------------------------------- GGTT memory

IntelIclUcGgtt::~IntelIclUcGgtt() {
  for (Slot& s : slots_) {
    if (!s.live) continue;
    (void)ggtt_.release(s.ggtt);   // the entries back to scratch before the memory goes
    s.memory.release();
    s.live = false;
  }
}

bool IntelIclUcGgtt::allocate(uint64_t bytes, uc::UcMemoryPlace place, uc::UcGgttBlock* out) {
  // Integrated parts have no device-local memory: both kinds are system memory. Stolen memory is only asked for the GSC's load buffer,
  // which Gen11 does not have.
  if (bytes == 0 || place == uc::UcMemoryPlace::Stolen || bytes > (uint64_t{1} << 32)) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  Slot* slot = nullptr;
  uint32_t index = 0;
  for (; index < kBlocks; ++index) {
    if (!slots_[index].live) {
      slot = &slots_[index];
      break;
    }
  }
  if (!slot) [[unlikely]] return false;
  const uint64_t rounded = (bytes + intel_mem::IntelMemGgtt::kPage - 1) & ~(intel_mem::IntelMemGgtt::kPage - 1);
  // 4: every address handed to the GPU lies below 2^39. The zeroes go to memory before the GuC can read them.
  if (!slot->memory.allocate(allocator_, rounded, intel_mem::IntelMemGgtt::kPage, driver::DmaZone::Anywhere) ||
      !dma_range_ok(slot->memory.bus(), slot->memory.size())) [[unlikely]] {
    slot->memory.release();
    return false;
  }
  slot->memory.view().fill(0);
  slot->memory.clean();
  intel_mem::GgttPlacement placement;
  placement.guc = true;   // at or above the WOPCM, below 0xFEE00000 (8)
  placement.cache = intel_mem::CacheLevel::Cached;
  uint64_t address = 0;
  if (ggtt_.allocate(rounded, placement, &address) != MemStatus::Ok) [[unlikely]] {
    slot->memory.release();
    return false;
  }
  if (ggtt_.bind_contiguous(address, slot->memory.bus(), rounded, intel_mem::CacheLevel::Cached) != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_.release(address);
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

void IntelIclUcGgtt::release(const uc::UcGgttBlock& block) {
  kernel::ScopedMutex lock(mutex_);
  if (block.cookie == 0 || block.cookie > kBlocks) [[unlikely]] return;
  Slot& s = slots_[block.cookie - 1];
  if (!s.live || s.ggtt != block.ggtt) [[unlikely]] return;
  (void)ggtt_.release(s.ggtt);
  s.memory.release();
  s.ggtt = 0;
  s.live = false;
}

uint32_t IntelIclUcGgtt::live() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Slot& s : slots_) n += s.live;
  return n;
}

// ---------------------------------------------------------------- forcewake

bool IntelIclUcForcewake::get_all() {
  const intel_mem::DomainMask mask = forcewake_.domains();
  if (mask == 0) return true;
  return forcewake_.get(mask) == intel_mem::ForcewakeStatus::Ok;
}

void IntelIclUcForcewake::put_all() {
  const intel_mem::DomainMask mask = forcewake_.domains();
  if (mask != 0) forcewake_.put(mask);
}

// ---------------------------------------------------------------- the GuC

namespace {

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

// GuCHuC.md 8.4 eng_state_size: the image minus its leading register-state block, which on Gen11 is the per-process status page and the
// register-state page (10.2): the first two pages of every image.
constexpr uint32_t kRegisterStateBytes = 2 * 4096;

}  // namespace

IntelIclUc::IntelIclUc(const IclUcResources& resources, IIclUcHost& host, const IclDevice& device, const IclTopology& topology,
                       const IclUcOptions& options)
    : resources_(resources), host_(host), device_(device), topology_(topology), options_(options),
      platform_(make_icl_uc_platform(device)) {
  build_engine_list();
}

ArrayView<const uc::UcMmioReg> IntelIclUc::engine_registers(IclEngine engine) const {
  const uint32_t index = static_cast<uint32_t>(engine);
  if (index >= kIclEngineCount || !topology_.has(engine)) return ArrayView<const uc::UcMmioReg>();
  return ArrayView<const uc::UcMmioReg>(registers_[index], register_count_[index]);
}

// 8.4 save/restore lists: what the unit programs per engine. The render engine's 16.2 rows (masked registers flagged, multicast ones
// steered to the default steering of 6.2: slice 0, the lowest enabled subslice) and every engine's FORCE_TO_NONPRIV slots (10.7). The
// GuCHuC unit adds RING_HWS_PGA and RING_IMR itself.
void IntelIclUc::build_engine_list() {
  engine_count_ = 0;
  uint32_t logical_video = 0, logical_enhance = 0;
  const uint32_t steer_subslice = default_steering_subslice(topology_);
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    const IclEngine engine = static_cast<IclEngine>(i);
    register_count_[i] = 0;
    if (!topology_.has(engine)) continue;
    const IclEngineInfo& info = engine_info(engine);
    uc::UcAdsEngine& e = engines_[engine_count_];
    e = uc::UcAdsEngine();
    e.guc_class = guc_class_of(info.engine_class);
    e.physical = info.instance;
    // Logical instances: the position among the present engines of the class (Ice Lake VCS2 alone is logical VCS0).
    e.logical = 0;
    if (info.engine_class == intel_mem::EngineClass::Video) e.logical = static_cast<uint8_t>(logical_video++);
    if (info.engine_class == intel_mem::EngineClass::VideoEnhance) e.logical = static_cast<uint8_t>(logical_enhance++);
    e.mmio_base = info.base;
    uint32_t& count = register_count_[i];
    if (engine == IclEngine::Rcs0) {
      for (const IclWorkaround& row : render_workarounds()) {
        if (!workaround_applies(row, device_) || count >= kMaxEngineRegisters) continue;
        uint32_t flags = (row.flags & kWaMasked) ? uc::kUcRegMasked : 0;
        if (row.flags & kWaMulticast) flags |= uc::uc_reg_steering(0, steer_subslice);
        registers_[i][count++] = uc::UcMmioReg{row.offset, flags};
      }
    }
    for (uint32_t slot = 0; slot < kWhitelistSlots && count < kMaxEngineRegisters; ++slot)
      registers_[i][count++] = uc::UcMmioReg{info.base + kWhitelistSlotBase + 4 * slot, 0};
    e.registers = ArrayView<const uc::UcMmioReg>(registers_[i], count);
    engine_of_[engine_count_] = engine;
    ++engine_count_;
  }
}

IclUcState IntelIclUc::settle(uc::UcGucError error) {
  failure_ = guc_->failure();
  // The HuC's state as the attempt left it (Gen11 has no GSC step: the GuC's authentication is the whole of it).
  uc::UcHucUserStatus huc = uc::uc_huc_user_status(guc_->huc_firmware().state(), uc::UcFetchResult::NotSelected, uc::UcHucAuthScheme::Guc, false);
  // A GuC that did not come up takes the HuC with it: a HuC that was only waiting for it reports the load failure.
  if (error != uc::UcGucError::Ok && huc == uc::UcHucUserStatus::NotLoaded) [[unlikely]] huc = uc::UcHucUserStatus::LoadFailed;
  if (error == uc::UcGucError::OutOfMemory) [[unlikely]] huc = uc::UcHucUserStatus::NoMemory;
  __atomic_store_n(&huc_user_, static_cast<uint8_t>(huc), __ATOMIC_RELEASE);
  if (error == uc::UcGucError::Ok) {
    set_state(IclUcState::Running);
    return IclUcState::Running;
  }
  const bool missing = error == uc::UcGucError::NotSupported || error == uc::UcGucError::FirmwareMissing;
  // The GT runs on execlists without the GuC: nothing of the attempt is kept (the GuC is left soft-reset where it answers).
  guc_->unload();
  guc_.reset();
  const IclUcState state = missing ? IclUcState::Missing : IclUcState::Failed;
  set_state(state);
  return state;
}

IclUcState IntelIclUc::start() {
  if (state() == IclUcState::Running) return IclUcState::Running;
  if (!resources_.mmio || !resources_.time || !resources_.allocator || !resources_.ggtt || !resources_.forcewake || !options_.load)
      [[unlikely]] {
    set_state(IclUcState::Off);
    return IclUcState::Off;
  }
  failure_ = uc::UcGucFailure();
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&huc_user_, static_cast<uint8_t>(uc::UcHucUserStatus::Disabled), __ATOMIC_RELEASE);
  uc::UcGucResources r;
  r.gt = resources_.mmio;
  r.time = resources_.time;
  r.allocator = resources_.allocator;
  r.ggtt = resources_.ggtt;
  r.forcewake = resources_.forcewake;
  r.firmware = resources_.firmware;
  uc::UcGucOptions o;
  o.disable_huc = !options_.huc;
  o.disable_gsc = true;            // no GSC on Gen11
  o.log = options_.log;
  o.log_level = options_.log_level;
  o.slpc = false;                  // 15.2: the host runs RPS (SLPC needs the fused limits of Gen12 and later)
  o.engine_activity = false;       // xe's interface only
  guc_.emplace(r, static_cast<uc::IUcGucOwner&>(*this), platform_, o);
  if (!resources_.firmware) [[unlikely]] {
    // UcGuc reports a missing source as missing files; say so without touching the hardware.
    guc_.reset();
    failure_.step = uc::UcGucStep::Fetch;
    const uc::UcHucUserStatus huc = options_.huc ? uc::UcHucUserStatus::Missing : uc::UcHucUserStatus::Disabled;
    __atomic_store_n(&huc_user_, static_cast<uint8_t>(huc), __ATOMIC_RELEASE);
    set_state(IclUcState::Missing);
    return IclUcState::Missing;
  }
  return settle(guc_->init());
}

void IntelIclUc::stop() {
  if (guc_.has_value()) {
    guc_->unload();
    guc_.reset();
  }
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  set_state(IclUcState::Off);
}

void IntelIclUc::suspend() {
  if (!guc_.has_value() || state() != IclUcState::Running) return;
  (void)guc_->suspend();   // Transport: the GuC did not answer; it is reloaded from reset either way
}

IclUcState IntelIclUc::resume() {
  if (!guc_.has_value()) return state();
  ++reloads_;
  return settle(guc_->resume());
}

IclUcState IntelIclUc::after_gt_reset() {
  __atomic_store_n(&reset_pending_, 0u, __ATOMIC_RELEASE);
  if (!guc_.has_value()) return state();
  in_gt_reset_ = true;
  const uc::UcGucError error = guc_->recover();
  in_gt_reset_ = false;
  ++reloads_;
  return settle(error);
}

void IntelIclUc::interrupt(uint16_t bits) {
  if (!guc_.has_value() || bits == 0) return;
  guc_->handle_interrupt(bits);
}

void IntelIclUc::service() {
  if (!guc_.has_value() || state() != IclUcState::Running) return;
  if (__atomic_exchange_n(&log_pending_, 0u, __ATOMIC_ACQ_REL) == 0) return;
  (void)guc_->log().flush(&guc_->ct(), this);   // NothingToDo or a transport error: the GuC asks again
}

uc::UcFirmwareState IntelIclUc::huc_state() const {
  return guc_.has_value() ? guc_->huc_firmware().state() : uc::UcFirmwareState::NotSupported;
}

int32_t IntelIclUc::huc_user_status() const {
  return uc::uc_huc_user_status_value(static_cast<uc::UcHucUserStatus>(__atomic_load_n(&huc_user_, __ATOMIC_ACQUIRE)));
}

bool IntelIclUc::huc_authenticated() {
  if (!guc_.has_value() || state() != IclUcState::Running || guc_->phase() != uc::UcGucPhase::Running) return false;
  const uint32_t value = resources_.mmio->read32(kHucLoadInfo);
  return value != 0xFFFFFFFFu && (value & kHucAuthenticated) != 0;
}

// ---------------------------------------------------------------- IUcGucOwner

bool IntelIclUc::discover(ConstByteView, uc::UcGucGtDescription* out) {
  // Gen11 has no hardware configuration table (GuCHuC.md 8.9): the topology of 7.3 is the description.
  if (engine_count_ == 0) [[unlikely]] return false;
  out->ads.engines = ArrayView<const uc::UcAdsEngine>(engines_, engine_count_);
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const uint8_t cls = engines_[i].guc_class;
    if (out->ads.golden[cls].context_bytes != 0) continue;   // one image per class
    out->ads.golden[cls] = uc::UcAdsGolden{IntelIclContext::image_bytes(engine_of_[i]), kRegisterStateBytes};
  }
  out->fill.slice_count = static_cast<uint32_t>(__builtin_popcount(topology_.slice_mask));
  out->fill.vdbox_sfc_mask = uc::uc_vdbox_sfc_mask(platform_, topology_.vdbox_mask, 0);
  out->opt_in.exposed_compute_engines = 0;
  return true;
}

bool IntelIclUc::record_golden_contexts(uc::UcAds& ads) {
  bool done[uc::kUcEngineClasses] = {};
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const uint8_t cls = engines_[i].guc_class;
    if (done[cls]) continue;
    const ByteView image = ads.golden_context(cls);
    if (image.empty()) continue;
    const ConstByteView source = host_.uc_default_image(engine_of_[i]);
    // The default image of 7.1 step 12 is exactly the class's image size; anything else means the GT has none to give.
    if (source.size() != image.size()) [[unlikely]] return false;
    if (!image.copy_from(source)) [[unlikely]] return false;
    ads.golden_written(cls);
    done[cls] = true;
  }
  return true;
}

bool IntelIclUc::reset_gt() {
  // Only after_gt_reset() calls recover(), after the GT ran its full reset (and re-initialised itself). Any other caller would want a GT
  // reset done under the GT's life-cycle lock, which this object cannot take: refuse.
  return in_gt_reset_;
}

void IntelIclUc::guc_restarted() {
  // Execlist submission: no context is registered with the GuC, so nothing is re-registered.
}

void IntelIclUc::reset_requested(uc::UcGucResetCause) {
  __atomic_add_fetch(&resets_asked_, 1u, __ATOMIC_RELAXED);
  if (__atomic_exchange_n(&reset_pending_, 1u, __ATOMIC_ACQ_REL) == 0) host_.uc_reset_wanted();
}

void IntelIclUc::on_guc_event(uint16_t, uint32_t, ArrayView<const uint32_t>) {
  // Submission, TLB and page-fault events belong to GuC submission, which this unit does not use: counted and dropped.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

void IntelIclUc::on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) {
  // The unit sends no fast requests of its own; the GuCHuC unit's are counted.
  __atomic_add_fetch(&refused_requests_, 1u, __ATOMIC_RELAXED);
}

void IntelIclUc::log_work_ready() { __atomic_store_n(&log_pending_, 1u, __ATOMIC_RELEASE); }

void IntelIclUc::gsc_load_ready() {
  // Gen11 has no GSC (the file table selects none); counted if a GuC ever says otherwise.
  __atomic_add_fetch(&unexpected_events_, 1u, __ATOMIC_RELAXED);
}

void IntelIclUc::on_log_data(uc::UcLogSection, ConstByteView first, ConstByteView second, bool) {
  // No log consumer exists in the kernel yet: the bytes are counted and the GuC's buffer handed back.
  __atomic_add_fetch(&log_bytes_, first.size() + second.size(), __ATOMIC_RELAXED);
}

}  // namespace hardware::intel_icl
