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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

namespace {

// How long suspend() waits for the G2H answers and completion events still due (15.3 "wait for outstanding G2H"; the document gives no
// bound: the CT response timeout).
constexpr uint64_t kSuspendDrainTimeoutUs = kCtResponseTimeoutUs;

bool firmware_usable(const UcFirmware& firmware) {
  const UcFirmwareState s = firmware.state();
  return s == UcFirmwareState::Available || s == UcFirmwareState::Loadable || s == UcFirmwareState::Transferred ||
         s == UcFirmwareState::Running;
}

}  // namespace

uint32_t uc_guc_ggtt_floor(const UcPlatform& platform) {
  const uint32_t table = uc_wopcm_size(platform);
  const uint32_t a = uc_wopcm_locked_size(platform, false), b = uc_wopcm_locked_size(platform, true);
  const uint32_t locked = a > b ? a : b;
  return table > locked ? table : locked;
}

const char* uc_guc_step_name(UcGucStep step) {
  switch (step) {
    case UcGucStep::None: return "none";
    case UcGucStep::Fetch: return "firmware fetch";
    case UcGucStep::SharedObjects: return "shared objects";
    case UcGucStep::Wopcm: return "WOPCM";
    case UcGucStep::MinimalBoot: return "minimal boot";
    case UcGucStep::Hwconfig: return "hwconfig";
    case UcGucStep::MinimalCt: return "CT after the minimal boot";
    case UcGucStep::Discovery: return "engine discovery";
    case UcGucStep::Ads: return "ADS";
    case UcGucStep::Boot: return "boot";
    case UcGucStep::Ct: return "CT";
    case UcGucStep::Golden: return "golden contexts";
    case UcGucStep::Features: return "feature and policy KLVs";
    case UcGucStep::Slpc: return "SLPC";
    case UcGucStep::GtReset: return "GT reset";
    case UcGucStep::SoftReset: return "soft reset";
    case UcGucStep::CtStop: return "CT stop";
  }
  return "?";
}

const char* uc_guc_error_name(UcGucError error) {
  switch (error) {
    case UcGucError::Ok: return "ok";
    case UcGucError::NotSupported: return "not supported";
    case UcGucError::FirmwareMissing: return "firmware missing";
    case UcGucError::FirmwareBad: return "firmware bad";
    case UcGucError::OutOfMemory: return "out of memory";
    case UcGucError::Hardware: return "hardware";
    case UcGucError::Transport: return "transport";
    case UcGucError::Owner: return "owner";
    case UcGucError::WrongPhase: return "wrong phase";
    case UcGucError::Busy: return "busy";
  }
  return "?";
}

const char* uc_guc_phase_name(UcGucPhase phase) {
  switch (phase) {
    case UcGucPhase::Off: return "off";
    case UcGucPhase::Running: return "running";
    case UcGucPhase::Suspended: return "suspended";
    case UcGucPhase::RuntimeSuspended: return "runtime suspended";
    case UcGucPhase::Failed: return "failed";
  }
  return "?";
}

UcGuc::UcGuc(const UcGucResources& r, IUcGucOwner& owner, const UcPlatform& platform, const UcGucOptions& options)
    : gt_(*r.gt),
      time_(*r.time),
      ggtt_(*r.ggtt),
      forcewake_(*r.forcewake),
      firmware_source_(r.firmware),
      owner_(owner),
      platform_(platform),
      options_(options),
      floor_(uc_guc_ggtt_floor(platform)),
      mmio_(*r.gt, *r.time, platform),
      ct_(mmio_, *r.ggtt, *r.time, platform, floor_, kGucGgttTop),
      interrupts_(*r.gt, platform),
      loader_(*r.gt, *r.time, platform),
      guc_fw_(*r.allocator, UcFirmwareKind::Guc),
      huc_fw_(*r.allocator, UcFirmwareKind::Huc),
      gsc_fw_(*r.allocator, UcFirmwareKind::Gsc),
      hwconfig_(*r.allocator),
      log_(*r.ggtt, floor_, kGucGgttTop),
      activity_(ct_, *r.ggtt, floor_, kGucGgttTop),
      huc_(*r.gt, *r.time, platform) {
  ct_.set_listener(this);
}

UcGucError UcGuc::fail(UcGucStep step, UcGucError error) {
  failure_.step = step;
  set_phase(UcGucPhase::Failed);
  return error;
}

// --- 7.1 step 1

UcGucError UcGuc::fetch_all() {
  guc_fw_.select(platform_, options_.disable_guc);
  huc_fw_.select(platform_, options_.disable_huc || options_.disable_guc);   // the GuC authenticates the HuC
  gsc_fw_.select(platform_, options_.disable_gsc || options_.disable_guc);
  if (guc_fw_.state() == UcFirmwareState::NotSupported || guc_fw_.state() == UcFirmwareState::Disabled) {
    // Not an error of this object: the family unit runs without the GuC (execlists). Nothing else is loaded either.
    huc_fw_.release();
    gsc_fw_.release();
    return UcGucError::NotSupported;
  }
  const UcFetchResult guc = guc_fw_.fetch(firmware_source_, ggtt_, floor_, kGucGgttTop);
  failure_.fetch = guc;
  if (guc != UcFetchResult::Ok) [[unlikely]] {
    failure_.step = UcGucStep::Fetch;
    if (guc == UcFetchResult::Missing) return UcGucError::FirmwareMissing;
    if (guc == UcFetchResult::OutOfMemory) return UcGucError::OutOfMemory;
    return UcGucError::FirmwareBad;
  }
  // A missing or bad HuC or GSC file is not fatal (7.1 step 1): the image keeps its state and the GT runs without it.
  (void)huc_fw_.fetch(firmware_source_, ggtt_, floor_, kGucGgttTop);
  (void)gsc_fw_.fetch(firmware_source_, ggtt_, floor_, kGucGgttTop);
  slpc_.emplace(ct_, ggtt_, time_, platform_, guc_fw_.release_version(), floor_, kGucGgttTop);
  return UcGucError::Ok;
}

// --- 7.1 step 3

UcGucError UcGuc::program_wopcm() {
  UcUpload guc, huc;
  if (!guc_fw_.upload(&guc)) [[unlikely]] {
    failure_.wopcm = UcWopcmError::NoRoom;
    return fail(UcGucStep::Wopcm, UcGucError::FirmwareBad);
  }
  const uint32_t huc_bytes = firmware_usable(huc_fw_) && huc_fw_.upload(&huc) ? huc.css.upload_size() : 0;
  UcWopcmError error;
  {
    UcForcewakeHold hold(forcewake_);
    if (!hold.held()) [[unlikely]] {
      failure_.boot.forcewake_timeout = true;
      return fail(UcGucStep::Wopcm, UcGucError::Hardware);
    }
    error = uc_wopcm_program(gt_, platform_, guc.css.upload_size(), huc_bytes, &wopcm_);
    if (error == UcWopcmError::None && !have_fused_) have_fused_ = uc_read_fused_frequencies(gt_, platform_, &fused_);
  }
  failure_.wopcm = error;
  if (error != UcWopcmError::None) [[unlikely]] return fail(UcGucStep::Wopcm, UcGucError::Hardware);
  // Every shared object was placed at or above floor_: a layout reaching above it would put them inside the WOPCM.
  if (wopcm_.ggtt_floor() > floor_) [[unlikely]] {
    failure_.wopcm = UcWopcmError::NoRoom;
    return fail(UcGucStep::Wopcm, UcGucError::Hardware);
  }
  return UcGucError::Ok;
}

// --- Upload and boot (7.1 steps 4 and 6.1/6.3)

UcGucError UcGuc::boot(const UcBootOptions& options, bool with_huc) {
  uint32_t params[kBootParamCount];
  const UcBootParamError params_error = uc_build_boot_params(platform_, guc_fw_.release_version(), options, params);
  failure_.params = params_error;
  if (params_error != UcBootParamError::None) [[unlikely]] return UcGucError::Hardware;
  UcUpload guc, huc;
  if (!guc_fw_.upload(&guc)) [[unlikely]] return UcGucError::FirmwareBad;
  if (guc_fw_.state() == UcFirmwareState::Available) (void)guc_fw_.mark_loadable();
  // The HuC goes in only where the WOPCM layout names the GuC's DMA engine its loading agent (a layout found locked may not, 7.2).
  const bool huc_ready = with_huc && wopcm_.huc_loading_agent && huc_fw_.state() == UcFirmwareState::Loadable && huc_fw_.upload(&huc);
  UcBootResult result = uc_boot_guc(loader_, forcewake_, gt_, time_, platform_, have_fused_ ? &fused_ : nullptr, huc_ready ? &huc : nullptr,
                                    guc, params);
  if (result.failed_step == UcBootStep::HucUpload) [[unlikely]] {
    // The HuC is not worth the GuC: load without it (it reports LoadFailed to user space).
    (void)huc_fw_.mark_load_failed();
    degraded_.huc_upload = true;
    result = uc_boot_guc(loader_, forcewake_, gt_, time_, platform_, have_fused_ ? &fused_ : nullptr, nullptr, guc, params);
  } else if (huc_ready && result.error == UcLoadError::None) {
    (void)huc_fw_.mark_transferred();
  }
  failure_.boot = result;
  if (result.forcewake_timeout || result.error != UcLoadError::None) [[unlikely]] {
    (void)guc_fw_.mark_load_failed();
    return UcGucError::Hardware;
  }
  (void)guc_fw_.mark_transferred();
  (void)guc_fw_.mark_running();
  return UcGucError::Ok;
}

// --- 7.1 step 4

UcGucError UcGuc::minimal_load() {
  UcAdsConfig config;
  config.platform = &platform_;
  config.minimal = true;
  config.private_data_size = guc_fw_.css().private_data_size;
  const UcAdsStatus created = minimal_ads_.create(ggtt_, floor_, kGucGgttTop, config);
  failure_.ads = created;
  if (created != UcAdsStatus::Ok) [[unlikely]]
    return fail(UcGucStep::SharedObjects, created == UcAdsStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Hardware);
  const UcAdsStatus filled = minimal_ads_.fill(UcAdsFill());
  failure_.ads = filled;
  if (filled != UcAdsStatus::Ok) [[unlikely]] return fail(UcGucStep::SharedObjects, UcGucError::Hardware);

  // Only the log, debug, ADS and device-id words (feature and workaround words 0).
  UcBootOptions options;
  options.minimal = true;
  options.log_ggtt = log_.ggtt();
  options.log = log_.sections();
  options.log_level = options_.log_level;
  options.ads_ggtt = static_cast<uint32_t>(minimal_ads_.ggtt());
  const UcGucError booted = boot(options, false);
  if (booted != UcGucError::Ok) [[unlikely]] return fail(UcGucStep::MinimalBoot, booted);

  if (uc_hwconfig_available(platform_)) {
    const UcHwconfigStatus status = hwconfig_.fetch(mmio_, ggtt_, platform_, floor_, kGucGgttTop);
    failure_.hwconfig = status;
    if (status != UcHwconfigStatus::Ok) [[unlikely]]
      return fail(UcGucStep::Hwconfig, status == UcHwconfigStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Transport);
  }
  const UcCtStatus ct = ct_.enable();
  failure_.ct = ct;
  if (ct != UcCtStatus::Ok) [[unlikely]] return fail(UcGucStep::MinimalCt, ct == UcCtStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Transport);
  return UcGucError::Ok;
}

// --- 7.1 step 5 (second half) and the first part of every reload: the firmware is gone, nothing talks to it.

void UcGuc::sanitize() {
  (void)ct_.disable(false);
  interrupts_.disable();
  guc_fw_.guc_was_reset();
  huc_fw_.guc_was_reset();
  __atomic_store_n(&reset_asked_, 0u, __ATOMIC_RELEASE);
}

// --- 7.1 step 6

UcGucError UcGuc::full_load(bool first) {
  degraded_ = UcGucDegraded();
  if (first) {
    description_.ads.platform = &platform_;
    description_.ads.minimal = false;
    description_.ads.private_data_size = guc_fw_.css().private_data_size;
    const UcAdsStatus created = ads_.create(ggtt_, floor_, kGucGgttTop, description_.ads);
    failure_.ads = created;
    if (created != UcAdsStatus::Ok) [[unlikely]] return fail(UcGucStep::Ads, created == UcAdsStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Hardware);
    minimal_ads_.release();
  }
  // 6.2: the full ADS, before every upload (the golden images stay).
  description_.fill.guc_release = guc_fw_.release_version();
  const UcAdsStatus filled = ads_.fill(description_.fill);
  failure_.ads = filled;
  if (filled != UcAdsStatus::Ok) [[unlikely]] return fail(UcGucStep::Ads, UcGucError::Hardware);

  // 6.2: page-fault queues owned by the main GAM controller (FEATURE bit 9 follows from the same rule in uc_feature_flags()).
  if (uc_uses_main_gamctrl_queues(platform_)) {
    UcForcewakeHold wake(forcewake_);
    if (!wake.held()) [[unlikely]] {
      failure_.boot.forcewake_timeout = true;
      return fail(UcGucStep::Ads, UcGucError::Hardware);
    }
    gt_.write32(reg::kMainGamctrlMode, reg::kMainGamctrlMode_QueueSelect.place(1));
  }
  // 6.1 and 6.3: HuC by DMA (the GuC held in reset), then the GuC with the whole parameter block.
  if (huc_fw_.state() == UcFirmwareState::Available) (void)huc_fw_.mark_loadable();
  UcBootOptions options;
  options.log_ggtt = log_.ggtt();
  options.log = log_.sections();
  options.log_level = options_.log_level;
  options.ads_ggtt = static_cast<uint32_t>(ads_.ggtt());
  options.slpc = slpc_wanted_;
  options.pxp_ctl = description_.pxp_ctl;
  options.psmi_logging = platform_.psmi_enabled;
  options.l2flush_opt = description_.l2flush_opt;
  const UcGucError booted = boot(options, true);
  if (booted != UcGucError::Ok) [[unlikely]] return fail(UcGucStep::Boot, booted);

  // 6.4: interrupt (Gen9 has none: the owner polls), CT, and SOFT_SCRATCH(15) read and cleared.
  if (interrupts_.supported()) (void)interrupts_.enable();
  const UcCtStatus ct = ct_.enable();
  failure_.ct = ct;
  if (ct != UcCtStatus::Ok) [[unlikely]] {
    interrupts_.disable();
    return fail(UcGucStep::Ct, ct == UcCtStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Transport);
  }
  const UcScratchEvents scratch = interrupts_.take_scratch_events();
  log_.note_scratch_events(scratch);

  // 6.5: golden contexts, recorded once; the GuC accepts the images after boot and later loads find them in the ADS.
  if (!golden_recorded_) {
    if (!owner_.record_golden_contexts(ads_)) [[unlikely]] return fail(UcGucStep::Golden, UcGucError::Owner);
    golden_recorded_ = true;
  }

  // 6.6: opt-in features, then the global render/compute yield policy (the other global policies are in the ADS).
  description_.opt_in.submission = guc_fw_.submission_version();
  uint32_t opted = 0;
  UcCtStatus features = uc_send_opt_in_features(ct_, ggtt_, floor_, kGucGgttTop, platform_, description_.opt_in, &opted);
  bool yield = false;
  if (features == UcCtStatus::Ok) features = uc_send_compute_yield(ct_, platform_, guc_fw_.submission_version(), &yield);
  failure_.ct = features;
  if (features != UcCtStatus::Ok) [[unlikely]] return fail(UcGucStep::Features, features == UcCtStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Transport);

  after_boot_extras();
  // A crash reported in SOFT_SCRATCH(15) before CT existed: the load is not trustworthy.
  if (scratch.crash_dump_posted || scratch.exception) [[unlikely]] {
    __atomic_store_n(&reset_asked_, 1u, __ATOMIC_RELEASE);
    owner_.reset_requested(UcGucResetCause::Crash);
  }
  ++loads_;
  set_phase(UcGucPhase::Running);
  return UcGucError::Ok;
}

// 6.7 to 6.10: the parts the GT can run without. A failure here is recorded in degraded() and the load goes on.
void UcGuc::after_boot_extras() {
  if (slpc_wanted_ && slpc_.has_value()) {
    UcSlpcStatus status = slpc_->start(fused_, options_.slpc_options);
    if (status == UcSlpcStatus::Ok) status = slpc_->finish_load();
    if (status != UcSlpcStatus::Ok) [[unlikely]] {
      degraded_.slpc = true;
      degraded_.slpc_status = status;
    } else {
      const UcSlpcStatus rc = slpc_->setup_gucrc(true);
      degraded_.gucrc = rc != UcSlpcStatus::Ok && rc != UcSlpcStatus::NotSupported;
    }
  }
  // 15.4: the 0x550C interface is xe's; i915's 0x550A is not implemented (status file).
  if (options_.engine_activity && !uc_follows_i915(platform_)) {
    const UcActivityStatus status = activity_.enable(options_.activity_functions);
    if (status != UcActivityStatus::Ok) [[unlikely]] {
      degraded_.activity = true;
      degraded_.activity_status = status;
    }
  }
  // 6.9: the GuC authenticates the HuC it just saw loaded (the GSC step follows in load_gsc()).
  if (huc_fw_.state() == UcFirmwareState::Transferred) {
    const UcHucStatus status = huc_.authenticate_by_guc(ct_, huc_fw_);
    if (status != UcHucStatus::Ok) [[unlikely]] {
      degraded_.huc_auth = true;
      degraded_.huc_status = status;
    }
  }
  // 6.10: the GSC worker (also after a reset: the firmware survives it, but the HuC needs its second authentication again).
  if (firmware_usable(gsc_fw_)) owner_.gsc_load_ready();
}

UcGucError UcGuc::init() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  const UcGucPhase phase = this->phase();
  if ((phase != UcGucPhase::Off && phase != UcGucPhase::Failed) || loads_ != 0) [[unlikely]] return UcGucError::WrongPhase;
  failure_ = UcGucFailure();
  // 1. Files.
  const UcGucError fetched = fetch_all();
  if (fetched == UcGucError::NotSupported) {
    set_phase(UcGucPhase::Off);
    return fetched;
  }
  if (fetched != UcGucError::Ok) [[unlikely]] {
    set_phase(UcGucPhase::Failed);
    return fetched;
  }
  // 2. The log buffer (the CT rings are allocated by their first enable(), the SLPC buffer by its first start()).
  const UcLogStatus log = log_.created() ? UcLogStatus::Ok : log_.create(options_.log);
  failure_.log = log;
  if (log != UcLogStatus::Ok) [[unlikely]] return fail(UcGucStep::SharedObjects, log == UcLogStatus::OutOfMemory ? UcGucError::OutOfMemory : UcGucError::Hardware);
  // 3. WOPCM (and the fused limits, under the same forcewake). SLPC needs those limits (15.1), which the document gives from Gen12 on.
  const UcGucError wopcm = program_wopcm();
  if (wopcm != UcGucError::Ok) [[unlikely]] return wopcm;
  slpc_wanted_ = options_.slpc && have_fused_;
  // 4. Minimal load.
  const UcGucError minimal = minimal_load();
  if (minimal != UcGucError::Ok) [[unlikely]] return minimal;
  // 5. Engine discovery, then reset and sanitize.
  description_ = UcGucGtDescription();
  const bool discovered = owner_.discover(hwconfig_.table(), &description_);
  sanitize();
  if (!discovered) [[unlikely]] return fail(UcGucStep::Discovery, UcGucError::Owner);
  // 6. Full load.
  return full_load(true);
}

// --- 7.6

UcGscStatus UcGuc::load_gsc(UcGsc& gsc, IUcCsmeProxy* csme) {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (phase() != UcGucPhase::Running) [[unlikely]] return UcGscStatus::NotLoaded;
  const UcGscStatus loaded = gsc.load(gsc_fw_);
  if (loaded != UcGscStatus::Ok) [[unlikely]] return loaded;
  // 7: the second HuC authentication, only after the GuC's.
  if (huc_.scheme() == UcHucAuthScheme::GucThenGsc && huc_fw_.state() == UcFirmwareState::Running && !gsc.huc_authenticated()) {
    const UcHucStatus status = huc_.authenticate_by_gsc(gsc, huc_fw_);
    if (status != UcHucStatus::Ok) [[unlikely]] {
      degraded_.huc_auth = true;
      degraded_.huc_status = status;
    }
  }
  // 8: the proxy, once there is a CSME interface to relay to.
  if (csme && gsc.state() != UcGscState::Running) return gsc.start_proxy(*csme);
  return UcGscStatus::Ok;
}

// --- 14

void UcGuc::handle_interrupt(uint16_t vector) {
  const UcGucInterrupt decoded = uc_decode_guc_interrupt(vector);
  if (decoded.guc2host && ct_.enabled()) ct_.receive();
  if (decoded.fatal_error) [[unlikely]] {
    if (__atomic_exchange_n(&reset_asked_, 1u, __ATOMIC_ACQ_REL) == 0) owner_.reset_requested(UcGucResetCause::FatalError);
  }
}

void UcGuc::poll_scratch() {
  const UcScratchEvents events = interrupts_.take_scratch_events();
  log_.note_scratch_events(events);
  if (events.crash_dump_posted || events.exception) [[unlikely]] {
    if (__atomic_exchange_n(&reset_asked_, 1u, __ATOMIC_ACQ_REL) == 0) owner_.reset_requested(UcGucResetCause::Crash);
  }
}

// --- CT listener (receive path)

void UcGuc::on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  if (log_.handle_event(action, payload)) {
    if (action == abi::kActionNotifyCrashDumpPosted || action == abi::kActionNotifyException) {
      if (__atomic_exchange_n(&reset_asked_, 1u, __ATOMIC_ACQ_REL) == 0) owner_.reset_requested(UcGucResetCause::Crash);
    } else {
      owner_.log_work_ready();
    }
    return;
  }
  owner_.on_guc_event(action, data0, payload);
}

void UcGuc::on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) {
  owner_.on_fast_request_failed(fence, action, error, hint);
}

void UcGuc::on_broken(UcCtBreak) {
  if (__atomic_exchange_n(&reset_asked_, 1u, __ATOMIC_ACQ_REL) == 0) owner_.reset_requested(UcGucResetCause::CtBroken);
}

// --- 15.3

UcGucError UcGuc::suspend() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  const UcGucPhase phase = this->phase();
  if (phase == UcGucPhase::Suspended) return UcGucError::Ok;
  if (phase == UcGucPhase::RuntimeSuspended) [[unlikely]] {
    // The CT is stopped with nothing outstanding; bring it back long enough to tear it down in order.
    if (interrupts_.supported()) (void)interrupts_.enable();
    (void)ct_.restart();
  } else if (phase != UcGucPhase::Running) [[unlikely]] {
    return UcGucError::WrongPhase;
  }
  // Wait for the outstanding G2H (answers and completion events the owner's last requests are due), draining it ourselves.
  const uint64_t deadline = time_.now_us() + kSuspendDrainTimeoutUs;
  for (;;) {
    const uint64_t now = time_.now_us();
    ct_.receive();
    if (ct_.credits_available() == ct_.credits_total() || !ct_.enabled()) break;
    if (now >= deadline) [[unlikely]] break;   // (the GuC is soft-reset below anyway; what was due is lost)
    time_.delay_us(kCtWaitPollUs);
  }
  (void)ct_.disable(false);
  // CLIENT_SOFT_RESET over MMIO: the GuC forgets all host state.
  const uint32_t request[1] = {hxg_request(HxgType::Request, abi::kActionClientSoftReset)};
  UcMmioReply reply;
  const UcMmioStatus status = mmio_.send(ArrayView<const uint32_t>(request, 1), &reply);
  failure_.mmio = status;
  interrupts_.disable();
  guc_fw_.guc_was_reset();
  huc_fw_.guc_was_reset();
  if (status != UcMmioStatus::Ok) [[unlikely]] {
    // The GuC did not answer: it is treated as gone (resume() resets and reloads it in any case).
    failure_.step = UcGucStep::SoftReset;
    set_phase(UcGucPhase::Suspended);
    return UcGucError::Transport;
  }
  set_phase(UcGucPhase::Suspended);
  return UcGucError::Ok;
}

UcGucError UcGuc::reload_locked(bool reset_gt) {
  sanitize();
  if (reset_gt && !owner_.reset_gt()) [[unlikely]] return fail(UcGucStep::GtReset, UcGucError::Owner);
  if (!ads_.created()) [[unlikely]] return fail(UcGucStep::Ads, UcGucError::WrongPhase);
  // The WOPCM registers survive a GT reset and are found locked; after power loss they are written again. Either way the layout must
  // still leave every shared object above it.
  const UcGucError wopcm = program_wopcm();
  if (wopcm != UcGucError::Ok) [[unlikely]] return wopcm;
  const UcGucError loaded = full_load(false);
  if (loaded != UcGucError::Ok) [[unlikely]] return loaded;
  owner_.guc_restarted();
  return UcGucError::Ok;
}

UcGucError UcGuc::resume() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  const UcGucPhase phase = this->phase();
  if (phase != UcGucPhase::Suspended && phase != UcGucPhase::Failed) [[unlikely]] return UcGucError::WrongPhase;
  if (loads_ == 0) [[unlikely]] return UcGucError::WrongPhase;   // never loaded: init() is the way in
  failure_ = UcGucFailure();
  return reload_locked(false);
}

UcGucError UcGuc::recover() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  const UcGucPhase phase = this->phase();
  if (phase == UcGucPhase::Off || loads_ == 0) [[unlikely]] return UcGucError::WrongPhase;
  failure_ = UcGucFailure();
  return reload_locked(true);
}

UcGucError UcGuc::runtime_suspend() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (phase() == UcGucPhase::RuntimeSuspended) return UcGucError::Ok;
  if (phase() != UcGucPhase::Running) [[unlikely]] return UcGucError::WrongPhase;
  ct_.receive();   // what has arrived gives its credit back
  const UcCtStatus stopped = ct_.stop();
  failure_.ct = stopped;
  if (stopped == UcCtStatus::Busy) return UcGucError::Busy;   // (the owner tries again once its requests completed)
  if (stopped != UcCtStatus::Ok) [[unlikely]] {
    failure_.step = UcGucStep::CtStop;
    return UcGucError::Transport;
  }
  interrupts_.disable();
  set_phase(UcGucPhase::RuntimeSuspended);
  return UcGucError::Ok;
}

UcGucError UcGuc::runtime_resume() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (phase() == UcGucPhase::Running) return UcGucError::Ok;
  if (phase() != UcGucPhase::RuntimeSuspended) [[unlikely]] return UcGucError::WrongPhase;
  if (interrupts_.supported()) (void)interrupts_.enable();
  const UcCtStatus restarted = ct_.restart();
  failure_.ct = restarted;
  if (restarted != UcCtStatus::Ok) [[unlikely]] {
    // The channel is broken (the listener asked for a reset): recover() reloads the GuC.
    interrupts_.disable();
    return fail(UcGucStep::CtStop, UcGucError::Transport);
  }
  set_phase(UcGucPhase::Running);
  ct_.receive();   // events the GuC posted while the host was stopped
  return UcGucError::Ok;
}

void UcGuc::unload() {
  const UcGucPhase phase = this->phase();
  if (phase == UcGucPhase::Running || phase == UcGucPhase::RuntimeSuspended) (void)suspend();
  kernel::ScopedMutex hold(lifecycle_mutex_);
  (void)ct_.disable(false);
  interrupts_.disable();
  // 15.1: the host's own frequency request at unload, min(cap, RPe).
  if (have_fused_) {
    UcForcewakeHold wake(forcewake_);
    if (wake.held()) uc_request_frequency(gt_, time_, uc_unload_frequency_mhz(platform_, fused_));
  }
  ct_.release();
  if (slpc_.has_value()) slpc_->release();
  activity_.release();
  log_.release();
  ads_.release();
  minimal_ads_.release();
  guc_fw_.release();
  huc_fw_.release();
  gsc_fw_.release();
  golden_recorded_ = false;
  loads_ = 0;
  set_phase(UcGucPhase::Off);
}

}  // namespace hardware::intel_uc
