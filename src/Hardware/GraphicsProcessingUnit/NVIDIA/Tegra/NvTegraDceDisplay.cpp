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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDceDisplay.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr NvTegraDceChip kChips[] = {
    {0x235, "T234D", "v04_02", NvTegraDceSoc::Tegra234, 0xC670, 0xC671, 0xC673, 0xC67A, 0xC67B, 0xC67D, 0xC67E, true},
    {0x23B, "T238D", "v04_03", NvTegraDceSoc::Tegra234, 0xC670, 0xC671, 0xC673, 0xC67A, 0xC67B, 0xC67D, 0xC67E, true},
    {0x265, "T264D", "v05_01", NvTegraDceSoc::Tegra264, 0xC970, 0xC971, 0xC973, 0xC97A, 0xC97B, 0xC97D, 0xC97E, false},
};

constexpr StringView kBandwidthPath = "read-1";
// RM classes of the objects created for the instance's own controls (GspRm.md 17.2).
constexpr uint32_t kClassRoot = 0x0000, kClassDevice = 0x0080, kClassSubdevice = 0x2080;
// NV0000_ALLOC_PARAMETERS in the 570-and-later layout (hClient, processID, processName[100], 8-aligned pOsPidInfo): 120 bytes.
constexpr uint32_t kRootParamsBytes = 120, kDeviceParamsBytes = 56, kSubdeviceParamsBytes = 4;
constexpr char kProcessName[] = "TheoryCraftOS display";

void put32(ByteView bytes, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }

}  // namespace

const NvTegraDceChip* dce_chip(uint32_t chip_id) {
  const uint32_t hidrev = dce_hidrev(chip_id);
  for (const NvTegraDceChip& chip : kChips) {
    if (chip.hidrev == hidrev) return &chip;
  }
  return nullptr;
}

const char* dce_display_error_name(NvTegraDceDisplay::Error error) {
  static constexpr const char* kNames[] = {"none",           "bad configuration", "unknown chip", "no bandwidth path", "power", "bandwidth", "DCE",
                                           "DCE_RM_INIT",    "RM objects",        "reset",        "no BPMP",           "BPMP",  "not running"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- Bandwidth (8.4).

void NvTegraDceBandwidth::initialize(driver::IResourceControl* resources, const driver::PlatformDevice* device, Request boot) {
  kernel::ScopedMutex hold(lock_);
  resources_ = resources;
  device_ = device;
  rm_ = Request{};
  client_ = boot;
  applied_ = Request{};
  pending_ = Request{};
  have_applied_ = pending_lower_ = unsupported_ = false;
  lower_at_us_ = 0;
}

driver::ResourceStatus NvTegraDceBandwidth::apply_locked() {
  if (unsupported_ || !resources_ || !device_) return driver::ResourceStatus::Ok;
  const Request wanted{max32(rm_.iso_kbps, client_.iso_kbps), max32(rm_.floor_kbps, client_.floor_kbps)};
  if (have_applied_ && wanted.iso_kbps == applied_.iso_kbps && wanted.floor_kbps == applied_.floor_kbps) return driver::ResourceStatus::Ok;
  // ICC: the average bandwidth and the floor (as icc_set_bw's average and peak).
  const driver::ResourceStatus status = resources_->set_bandwidth(*device_, kBandwidthPath, wanted.iso_kbps, wanted.floor_kbps);
  if (status == driver::ResourceStatus::Unsupported) {
    unsupported_ = true;   // the platform has no bandwidth control (9.4: accepted)
    return status;
  }
  if (status != driver::ResourceStatus::Ok) [[unlikely]] return status;
  applied_ = wanted;
  have_applied_ = true;
  return status;
}

driver::ResourceStatus NvTegraDceBandwidth::apply_boot() {
  kernel::ScopedMutex hold(lock_);
  return apply_locked();
}

driver::ResourceStatus NvTegraDceBandwidth::rm_request(Request request) {
  kernel::ScopedMutex hold(lock_);
  rm_ = request;
  return apply_locked();
}

driver::ResourceStatus NvTegraDceBandwidth::before_modeset(Request request) {
  kernel::ScopedMutex hold(lock_);
  client_.iso_kbps = max32(client_.iso_kbps, request.iso_kbps);
  client_.floor_kbps = max32(client_.floor_kbps, request.floor_kbps);
  return apply_locked();
}

driver::ResourceStatus NvTegraDceBandwidth::after_flip(Request request, uint64_t now_us) {
  kernel::ScopedMutex hold(lock_);
  if (request.iso_kbps >= client_.iso_kbps && request.floor_kbps >= client_.floor_kbps) {
    pending_lower_ = false;
    client_ = request;
    return apply_locked();
  }
  // A raise of either part is taken now; the lowering waits until 30 s after this flip.
  client_.iso_kbps = max32(client_.iso_kbps, request.iso_kbps);
  client_.floor_kbps = max32(client_.floor_kbps, request.floor_kbps);
  pending_ = request;
  pending_lower_ = true;
  lower_at_us_ = now_us + kLowerAfterUs;
  return apply_locked();
}

driver::ResourceStatus NvTegraDceBandwidth::poll(uint64_t now_us) {
  kernel::ScopedMutex hold(lock_);
  if (!pending_lower_ || now_us < lower_at_us_) return driver::ResourceStatus::Ok;
  pending_lower_ = false;
  client_ = pending_;
  return apply_locked();
}

void NvTegraDceBandwidth::release() {
  kernel::ScopedMutex hold(lock_);
  if (have_applied_ && !unsupported_ && resources_ && device_ && (applied_.iso_kbps | applied_.floor_kbps) != 0) {
    (void)resources_->set_bandwidth(*device_, kBandwidthPath, 0, 0);
  }
  rm_ = client_ = applied_ = pending_ = Request{};
  have_applied_ = pending_lower_ = false;
}

NvTegraDceBandwidth::Request NvTegraDceBandwidth::applied() {
  kernel::ScopedMutex hold(lock_);
  return applied_;
}

bool NvTegraDceBandwidth::controlled() {
  kernel::ScopedMutex hold(lock_);
  return !unsupported_ && resources_ && device_;
}

// --- The display.

NvTegraDceDisplay::Error NvTegraDceDisplay::fail(const char* step, Error error) {
  (void)status_.assign(step);
  return error;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::start(const Config& config) {
  if (running_) return Error::None;
  if (!config.display || !config.resources || !config.time || !config.nvdisplay) [[unlikely]] return fail("bad configuration", Error::BadConfig);
  config_ = config;
  chip_ = dce_chip(config.chip_id);
  if (!chip_ || chip_->soc != config.dce.soc) [[unlikely]] return fail("unknown nvidia,disp-sw-soc-chip-id", Error::UnknownChip);
  if (!config.has_bandwidth_path) [[unlikely]] return fail("no read-1 interconnect path", Error::NoBandwidthPath);

  // 9.5: the display partition (runtime PM get).
  const driver::ResourceStatus power = config.resources->power_on(*config.display, StringView());
  if (power != driver::ResourceStatus::Ok) [[unlikely]] return fail("the display partition did not power up", Error::Power);
  powered_ = true;

  // 8.4: the boot-time bandwidth.
  bandwidth_.initialize(config.resources, config.display, config.boot_bandwidth);
  const driver::ResourceStatus icc = bandwidth_.apply_boot();
  if (icc != driver::ResourceStatus::Ok && icc != driver::ResourceStatus::Unsupported) [[unlikely]] {
    stop();
    return fail("the boot bandwidth was refused", Error::Bandwidth);
  }

  // 12 step 2: the DCE (its events come to this object).
  NvTegraDce::Config dce = config.dce;
  dce.events = this;
  dce.time = config.time;
  if (!dce.interrupts) dce.interrupts = config.interrupts;
  config_.dce = dce;
  const NvTegraDce::Error started = dce_.start(dce);
  if (started != NvTegraDce::Error::None) [[unlikely]] {
    stop();
    (void)status_.assign("DCE: ");
    (void)status_.append(dce_.failed_step() ? dce_.failed_step() : "");
    (void)status_.append(": ");
    (void)status_.append(dce_error_name(started));
    return Error::Dce;
  }

  // Step 3: DCE_RM_INIT, the build check, the instance's own RM objects.
  const Error rm = bring_up_rm(false);
  if (rm != Error::None) [[unlikely]] {
    stop();
    return rm;
  }
  attach_line();
  running_ = true;
  suspended_ = false;
  status_.clear();
  (void)status_.append(chip_->rm_chip);
  (void)status_.append(" display ");
  (void)status_.append(chip_->ip);
  (void)status_.append(" through the DCE, RM build ");
  (void)status_.append(build_.c_str());
  if (!build_matches_) (void)status_.append(" (not the build this driver follows)");
  if (!bandwidth_.controlled()) (void)status_.append(", no bandwidth control");
  return Error::None;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::bring_up_rm(bool from_resume) {
  uint32_t client = 0;
  NvTegraDce::Error e = dce_.rm_init(!from_resume, from_resume, config_.limits, &client);
  if (e != NvTegraDce::Error::None) [[unlikely]] {
    (void)status_.assign("DCE_RM_INIT: ");
    (void)status_.append(dce_error_name(e));
    return Error::RmInit;
  }
  rm_up_ = true;
  if (from_resume) return Error::None;
  internal_client_ = client;
  // 6.2 step 2: NV0000_CTRL_CMD_SYSTEM_GET_BUILD_VERSION_V2 on the internal client. (OpenRM only warns on a mismatch; so does this.)
  ByteView params(build_params_, sizeof(build_params_));
  params.fill(0);
  uint32_t status = 0;
  e = dce_.rm_control(client, client, dce::kCtrlGetBuildVersionV2, params, &status);
  if (e != NvTegraDce::Error::None || status != 0) [[unlikely]] {
    (void)status_.assign("the DCE RM build version could not be read");
    return Error::RmInit;
  }
  build_.clear();
  uint32_t length = 0;
  while (length < 256 && params[length] != 0) ++length;
  if (length == 256) [[unlikely]] {
    (void)status_.assign("the DCE RM build version is not a string");
    return Error::RmInit;
  }
  for (uint32_t i = 0; i < length && i < 63; ++i) (void)build_.push_back(static_cast<char>(params[i]));
  build_matches_ = StringView(build_.c_str()).equals(StringView(kDriverVersion));
  return create_objects();
}

NvTegraDceDisplay::Error NvTegraDceDisplay::create_objects() {
  uint8_t storage[kRootParamsBytes] = {};
  ByteView root(storage, kRootParamsBytes);
  put32(root, 0, kClient);
  put32(root, 4, 0xFFFFFFFF);
  for (uint32_t i = 0; kProcessName[i] != 0; ++i) root[8 + i] = static_cast<uint8_t>(kProcessName[i]);
  uint32_t status = 0;
  NvTegraDce::Error e = dce_.rm_alloc(kClient, kClient, kClient, kClassRoot, root, &status);
  if (e != NvTegraDce::Error::None || status != 0) [[unlikely]] {
    (void)status_.assign("the RM client could not be created");
    return Error::RmObjects;
  }
  uint8_t device_storage[kDeviceParamsBytes] = {};
  ByteView device(device_storage, kDeviceParamsBytes);
  put32(device, 4, kClient);   // hClientShare
  e = dce_.rm_alloc(kClient, kClient, kDevice, kClassDevice, device, &status);
  if (e != NvTegraDce::Error::None || status != 0) [[unlikely]] {
    (void)dce_.rm_free(kClient, kClient, kClient, &status);
    (void)status_.assign("the RM device could not be created");
    return Error::RmObjects;
  }
  uint8_t subdevice_storage[kSubdeviceParamsBytes] = {};
  ByteView subdevice(subdevice_storage, kSubdeviceParamsBytes);
  e = dce_.rm_alloc(kClient, kDevice, kSubdevice, kClassSubdevice, subdevice, &status);
  if (e != NvTegraDce::Error::None || status != 0) [[unlikely]] {
    (void)dce_.rm_free(kClient, kClient, kDevice, &status);
    (void)dce_.rm_free(kClient, kClient, kClient, &status);
    (void)status_.assign("the RM subdevice could not be created");
    return Error::RmObjects;
  }
  objects_ = true;
  return Error::None;
}

void NvTegraDceDisplay::free_objects() {
  if (!objects_) return;
  uint32_t status = 0;
  (void)dce_.rm_free(kClient, kDevice, kSubdevice, &status);
  (void)dce_.rm_free(kClient, kClient, kDevice, &status);
  (void)dce_.rm_free(kClient, kClient, kClient, &status);   // (freeing the client frees whatever is left under it)
  objects_ = false;
}

void NvTegraDceDisplay::stop() {
  detach_line();
  if (dce_.running()) {
    free_objects();
    if (rm_up_) {
      uint32_t client = 0;
      (void)dce_.rm_init(false, false, config_.limits, &client);   // 6.2 step 3: shutdown
    }
  }
  rm_up_ = false;
  objects_ = false;
  dce_.stop();
  bandwidth_.release();
  if (powered_) (void)config_.resources->power_off(*config_.display, StringView());
  powered_ = false;
  running_ = false;
  suspended_ = false;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::suspend(bool hibernate) {
  if (!running_ || suspended_) return Error::None;
  // 6.2 step 4: LOW_POWER_MODE_ENTER {bInPMTransition = true, newPMLevel}.
  uint8_t storage[dce::kLowPowerModeBytes] = {};
  ByteView params(storage);
  params[0] = 1;
  put32(params, 4, hibernate ? dce::kPowerLevelHibernate : dce::kPowerLevelSuspend);
  uint32_t status = 0;
  const NvTegraDce::Error e = dce_.rm_control(kClient, kSubdevice, dce::kCtrlLowPowerModeEnter, params, &status);
  if (e != NvTegraDce::Error::None || status != 0) [[unlikely]] {
    (void)status_.assign("running: the DCE RM refused to enter low power");
    return Error::RmInit;
  }
  detach_line();
  (void)config_.resources->power_off(*config_.display, StringView());
  powered_ = false;
  suspended_ = true;
  (void)status_.assign("suspended");
  return Error::None;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::resume() {
  if (!running_ || !suspended_) return Error::None;
  if (config_.resources->power_on(*config_.display, StringView()) != driver::ResourceStatus::Ok) [[unlikely]] {
    (void)status_.assign("suspended: the display partition did not power up");
    return Error::Power;
  }
  powered_ = true;
  // 6.2 step 5. If the DCE itself lost its state (SC7), its channels are gone and so is its RM: bootstrap it again, then initialize a fresh RM
  // (bInit, the build check and this instance's objects) as at start. (An assumption: the document gives no SC7 sequence; see the status file.)
  Error e = bring_up_rm(true);
  if (e != Error::None) {
    dce_.stop();
    rm_up_ = objects_ = false;
    const NvTegraDce::Error started = dce_.start(config_.dce);
    if (started != NvTegraDce::Error::None || (e = bring_up_rm(false)) != Error::None) [[unlikely]] {
      (void)config_.resources->power_off(*config_.display, StringView());
      powered_ = false;
      (void)status_.assign("suspended: the DCE did not come back");
      return started != NvTegraDce::Error::None ? Error::Dce : e;
    }
  }
  attach_line();
  suspended_ = false;
  (void)status_.assign("running (resumed)");
  return Error::None;
}

void NvTegraDceDisplay::poll() {
  if (!running_) return;
  dce_.poll();
  (void)work_.pump();
  if (!attached_ && !suspended_) (void)display_interrupt(this);   // no line: the routine's reads, polled
  deliver_display_interrupts();
  (void)bandwidth_.poll(config_.time->now_us());
}

NvTegraDce::Error NvTegraDceDisplay::rm_alloc(uint32_t client, uint32_t parent, uint32_t object, uint32_t class_id, ByteView params, uint32_t* status) {
  if (!running_ || suspended_) [[unlikely]] return NvTegraDce::Error::NotRunning;
  return dce_.rm_alloc(client, parent, object, class_id, params, status);
}
NvTegraDce::Error NvTegraDceDisplay::rm_control(uint32_t client, uint32_t object, uint32_t command, ByteView params, uint32_t* status) {
  if (!running_ || suspended_) [[unlikely]] return NvTegraDce::Error::NotRunning;
  return dce_.rm_control(client, object, command, params, status);
}
NvTegraDce::Error NvTegraDceDisplay::rm_free(uint32_t client, uint32_t parent, uint32_t object, uint32_t* status) {
  if (!running_ || suspended_) [[unlikely]] return NvTegraDce::Error::NotRunning;
  return dce_.rm_free(client, parent, object, status);
}

NvTegraDceDisplay::Error NvTegraDceDisplay::set_refresh_limit(bool enabled) {
  if (!running_) [[unlikely]] return Error::NotRunning;
  if (!config_.bpmp) [[unlikely]] return Error::NoBpmp;
  uint8_t request[4] = {};
  put32(ByteView(request), 0, enabled ? 1 : 0);
  if (config_.bpmp->transfer(kMrqEmcDispRfl, ConstByteView(request), ByteView()) != 0) [[unlikely]] return Error::Bpmp;
  return Error::None;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::pulse(StringView reset) {
  const driver::ResourceStatus asserted = config_.resources->reset_assert(*config_.display, reset);
  if (asserted == driver::ResourceStatus::NotFound) return Error::None;   // (the node does not name it: Tegra264 has no dsi_core_reset)
  if (asserted != driver::ResourceStatus::Ok) [[unlikely]] return Error::Reset;
  if (config_.resources->reset_release(*config_.display, reset) != driver::ResourceStatus::Ok) [[unlikely]] return Error::Reset;
  return Error::None;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::device_reset() {
  if (!config_.display || !config_.resources) [[unlikely]] return Error::NotRunning;
  if (config_.skip_clocks_and_resets) return Error::None;
  static constexpr StringView kResets[] = {"nvdisplay_reset", "dpaux0_reset", "dsi_core_reset"};
  for (StringView name : kResets) {
    const Error e = pulse(name);
    if (e != Error::None) [[unlikely]] return e;
  }
  return Error::None;
}

NvTegraDceDisplay::Error NvTegraDceDisplay::mipi_calibration_reset() {
  if (!config_.display || !config_.resources) [[unlikely]] return Error::NotRunning;
  if (config_.skip_clocks_and_resets) return Error::None;
  return pulse("mipi_cal_reset");
}

// --- The "nvdisplay" interrupt (7).

void NvTegraDceDisplay::attach_line() {
  if (attached_ || !config_.interrupts || !config_.has_nvdisplay_line) return;
  attached_ = config_.interrupts->attach(config_.nvdisplay_line, config_.line_level, config_.line_active_high, &display_interrupt, this, "nv-tegra-nvdisplay");
  if (attached_) (void)work_.start("nv-tegra-nvdisplay", &display_work, this);
}

void NvTegraDceDisplay::detach_line() {
  if (!attached_) return;
  config_.interrupts->detach(config_.nvdisplay_line, &display_interrupt, this);
  attached_ = false;
  work_.stop();
}

bool NvTegraDceDisplay::display_interrupt(void* context) {
  NvTegraDceDisplay& self = *static_cast<NvTegraDceDisplay*>(context);
  driver::IRegisterSpace& r = *self.config_.nvdisplay;
  const uint64_t bytes = r.length();
  const auto at = [bytes](uint32_t discrete) { return nvdisplay_offset(discrete, bytes); };
  const Optional<uint64_t> dispatch_at = at(nvdisp::kRmIntrDispatch);
  if (!dispatch_at.has_value()) [[unlikely]] return false;
  const uint32_t dispatch = r.read32(dispatch_at.value());
  if (dispatch == 0xFFFFFFFF) [[unlikely]] return false;   // the partition is off
  bool claimed = false;
  for (uint32_t head = 0; head < nvdisp::kMaxHeads; ++head) {
    if ((dispatch & (1u << head)) == 0) continue;
    const Optional<uint64_t> stat_at = at(nvdisp::rm_intr_stat_head_timing(head)), clear_at = at(nvdisp::evt_stat_head_timing(head));
    if (!stat_at.has_value() || !clear_at.has_value()) [[unlikely]] continue;
    const uint32_t mine = r.read32(stat_at.value()) & nvdisp::kHeadTimingCpuBits;
    if (mine == 0) continue;   // (the other bits are the DCE's)
    r.write32(clear_at.value(), mine);
    __atomic_fetch_or(&self.pending_heads_[head], mine, __ATOMIC_ACQ_REL);
    claimed = true;
  }
  if (dispatch & nvdisp::kDispatchCtrlDisp) {
    const Optional<uint64_t> ctrl_at = at(nvdisp::kRmIntrStatCtrlDisp), sem_at = at(nvdisp::kEvtStatSemWin);
    if (ctrl_at.has_value() && sem_at.has_value() && (r.read32(ctrl_at.value()) & nvdisp::kCtrlDispWinSem)) {
      const uint32_t windows = r.read32(sem_at.value());
      if (windows != 0) {
        r.write32(sem_at.value(), windows);
        __atomic_fetch_or(&self.pending_windows_, windows, __ATOMIC_ACQ_REL);
        claimed = true;
      }
    }
  }
  if (!claimed) {
    if (dispatch != 0) __atomic_add_fetch(&self.unclaimed_, 1, __ATOMIC_RELAXED);
    return false;
  }
  self.work_.signal();
  return true;
}

void NvTegraDceDisplay::display_work(void* context) {
  NvTegraDceDisplay& self = *static_cast<NvTegraDceDisplay*>(context);
  self.deliver_display_interrupts();
  (void)self.bandwidth_.poll(self.config_.time->now_us());
}

void NvTegraDceDisplay::deliver_display_interrupts() {
  INvTegraDceDisplayClient* client = config_.client;
  for (uint32_t head = 0; head < nvdisp::kMaxHeads; ++head) {
    uint32_t bits = __atomic_exchange_n(&pending_heads_[head], 0, __ATOMIC_ACQ_REL);
    if (bits == 0 || !client) continue;
    if (bits & nvdisp::kRgLineA) client->rg_line(head, 0);
    if (bits & nvdisp::kRgLineB) client->rg_line(head, 1);
    for (uint32_t sem = (bits & nvdisp::kRgSemaphores) >> 16; sem != 0; sem &= sem - 1) client->rg_semaphore(head, static_cast<uint32_t>(__builtin_ctz(sem)));
  }
  uint32_t windows = __atomic_exchange_n(&pending_windows_, 0, __ATOMIC_ACQ_REL);
  if (!client) return;
  for (; windows != 0; windows &= windows - 1) client->window_semaphore(static_cast<uint32_t>(__builtin_ctz(windows)));
}

// --- DCE events (6.3).

void NvTegraDceDisplay::post_event(const NvTegraDcePostEvent& event, ConstByteView data) {
  if (config_.client) config_.client->post_event(event, data);
}
void NvTegraDceDisplay::rg_line_interrupt(uint32_t head, uint32_t rg_interrupt) {
  if (config_.client) config_.client->rg_line_interrupt(head, rg_interrupt);
}
void NvTegraDceDisplay::display_modeset(bool start, uint32_t iso_kbps, uint32_t floor_kbps) {
  (void)bandwidth_.rm_request(NvTegraDceBandwidth::Request{iso_kbps, floor_kbps});   // 8.4: the RM's part of the maximum
  if (config_.client) config_.client->display_modeset(start, iso_kbps, floor_kbps);
}

}  // namespace hardware::nv_tegra
