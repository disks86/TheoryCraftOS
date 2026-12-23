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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayHub.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using namespace dc_reg;
using driver::ResourceStatus;

constexpr StringView kGroupResets[kHubWindowGroups] = {"wgrp0", "wgrp1", "wgrp2", "wgrp3", "wgrp4", "wgrp5"};

}  // namespace

bool NvTegraDisplayHub::initialize(const Config& config) {
  if (!config.device || !config.soc || !config.time) [[unlikely]] return false;
  if (config.soc->soc != NvTegraSoc::Tegra186 && config.soc->soc != NvTegraSoc::Tegra194) [[unlikely]] return false;
  config_ = config;
  initialized_ = true;
  (void)status_.assign("off");
  return true;
}

bool NvTegraDisplayHub::add_head(NvTegraDc* head) {
  kernel::ScopedMutex guard(mutex_);
  if (!head || head->pipe() >= kHubHeads || heads_[head->pipe()] || users_ != 0) [[unlikely]] return false;
  heads_[head->pipe()] = head;
  return true;
}

void NvTegraDisplayHub::fail(const char* step, StringView name, ResourceStatus status) {
  status_.clear();
  (void)status_.append("display hub: ");
  (void)status_.append(step);
  (void)status_.append(" ");
  (void)status_.append(name);
  (void)status_.append(": ");
  (void)status_.append(driver::resource_status_name(status));
}

int NvTegraDisplayHub::clock_on(const driver::PlatformDevice& device, StringView name) {
  const ResourceStatus status = config_.resources->clock_enable(device, name);
  if (status == ResourceStatus::Unsupported) return 0;
  if (status != ResourceStatus::Ok) [[unlikely]] {
    fail("clock", name, status);
    return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
  }
  if (undo_count_ >= kMaxUndo) [[unlikely]] return E::kEinval;
  Undo& undo = undo_[undo_count_++];
  undo.kind = Undo::Kind::ClockOff;
  undo.device = &device;
  (void)undo.name.assign(name);
  return 0;
}

bool NvTegraDisplayHub::unwind(bool report) {
  bool ok = true;
  while (undo_count_ != 0) {
    const Undo& undo = undo_[--undo_count_];
    const ResourceStatus status = undo.kind == Undo::Kind::ResetAssert ? config_.resources->reset_assert(*undo.device, undo.name.view())
                                                                         : config_.resources->clock_disable(*undo.device, undo.name.view());
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] {
      ok = false;
      if (report) fail("power-down", undo.name.view(), status);
    }
  }
  return ok;
}

// 7.3 step 1: "disp", "dsc" (Tegra186), "hub", each head's "dc" clock, then the "misc" reset released.
int NvTegraDisplayHub::power_up() {
  undo_count_ = 0;
  if (!config_.resources) return 0;
  const driver::PlatformDevice& hub = *config_.device;
  int error = clock_on(hub, "disp");
  if (error == 0 && config_.soc->soc == NvTegraSoc::Tegra186) error = clock_on(hub, "dsc");
  if (error == 0) error = clock_on(hub, "hub");
  for (uint32_t i = 0; i < kHubHeads && error == 0; ++i) {
    if (heads_[i]) error = clock_on(*heads_[i]->config().device, "dc");
  }
  if (error == 0) {
    const ResourceStatus status = config_.resources->reset_release(hub, "misc");
    if (status == ResourceStatus::Ok) {
      Undo& undo = undo_[undo_count_++];
      undo.kind = Undo::Kind::ResetAssert;
      undo.device = &hub;
      (void)undo.name.assign("misc");
    } else if (status != ResourceStatus::Unsupported) [[unlikely]] {
      fail("reset", "misc", status);
      error = E::kEio;
    }
  }
  if (error != 0) [[unlikely]] (void)unwind(false);
  return error;
}

void NvTegraDisplayHub::power_down() {
  if (config_.resources && unwind(true)) (void)status_.assign("off");
}

int NvTegraDisplayHub::get() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (users_ == 0) {
    const int error = power_up();
    if (error != 0) [[unlikely]] return error;
    __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
    (void)status_.assign("running");
  }
  ++users_;
  return 0;
}

void NvTegraDisplayHub::put() {
  kernel::ScopedMutex guard(mutex_);
  if (users_ == 0) [[unlikely]] return;
  if (--users_ != 0) return;
  power_down();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
}

// --- window groups

int NvTegraDisplayHub::group_get(uint32_t group) {
  if (group_users_[group] == 0 && config_.resources) {
    const ResourceStatus status = config_.resources->reset_release(*config_.device, kGroupResets[group]);
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] {
      fail("reset", kGroupResets[group], status);
      return E::kEio;
    }
  }
  ++group_users_[group];
  return 0;
}

void NvTegraDisplayHub::group_put(uint32_t group) {
  if (group_users_[group] == 0) [[unlikely]] return;
  if (--group_users_[group] == 0 && config_.resources) {
    const ResourceStatus status = config_.resources->reset_assert(*config_.device, kGroupResets[group]);
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] fail("reset", kGroupResets[group], status);
  }
}

// 7.3 step 4, 1-8.
void NvTegraDisplayHub::setup_window(NvTegraDc& head, uint32_t w) {
  head.window_write(w, DC_WIN_CORE_IHUB_LINEBUF_CONFIG,
                    head.window_read(w, DC_WIN_CORE_IHUB_LINEBUF_CONFIG) | DC_WIN_CORE_IHUB_LINEBUF_CONFIG_::MODE_FOUR_LINES);
  head.window_write(w, DC_WIN_CORE_IHUB_WGRP_FETCH_METER, DC_WIN_CORE_IHUB_WGRP_FETCH_METER_::SLOTS(1));
  head.window_write(w, DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA,
                    head.window_read(w, DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA) & ~DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA_::LATENCY_CTL_MODE_ENABLE);
  head.window_write(w, DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB,
                    head.window_read(w, DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB) | DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB_::WATERMARK_MASK);
  head.window_write(w, DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER,
                    DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER_::PIPE_METER_INT(0) | DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER_::PIPE_METER_FRAC(0));
  head.window_write(w, DC_WIN_CORE_IHUB_WGRP_POOL_CONFIG, DC_WIN_CORE_IHUB_WGRP_POOL_CONFIG_::MEMPOOL_ENTRIES(0x331));
  namespace tg = DC_WIN_CORE_IHUB_THREAD_GROUP_;
  head.window_write(w, DC_WIN_CORE_IHUB_THREAD_GROUP,
                    (head.window_read(w, DC_WIN_CORE_IHUB_THREAD_GROUP) & ~tg::THREAD_NUM_MASK) | tg::THREAD_NUM(w) | tg::THREAD_GROUP_ENABLE);
  namespace co = DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF_;
  uint32_t index = 0;
  for (uint32_t coefficient : tables::kScalerCoefficients) {
    head.window_write(w, DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF, co::COEFF_INDEX(index) | co::COEFF_DATA(coefficient));
    ++index;
  }
}

int NvTegraDisplayHub::assign(NvTegraDc& head, uint32_t window) {
  if (window >= kHubWindowGroups || head.pipe() >= kHubHeads || heads_[head.pipe()] != &head) [[unlikely]] return E::kEinval;
  NvTegraDc* parent = heads_[tables::kWindowGroupHead[window]];   // window n is in group n; the group's head powers it (7.3 step 2)
  if (!parent) [[unlikely]] return E::kEnodev;
  int error = parent->power_get();
  if (error != 0) [[unlikely]] return error;
  {
    kernel::ScopedMutex guard(mutex_);
    namespace ow = DC_WIN_CORE_WINDOWGROUP_SET_CONTROL_;
    const uint32_t control = head.window_read(window, DC_WIN_CORE_WINDOWGROUP_SET_CONTROL);
    const uint32_t owner = control & ow::OWNER_MASK;
    if (owner != kWindowUnowned && owner != head.pipe()) [[unlikely]] {
      error = E::kEbusy;
    } else {
      error = group_get(window);
      if (error == 0) {
        head.window_write(window, DC_WIN_CORE_WINDOWGROUP_SET_CONTROL, (control & ~ow::OWNER_MASK) | ow::OWNER(head.pipe()));
        __atomic_store_n(&owners_[window], head.pipe(), __ATOMIC_RELEASE);
        setup_window(head, window);
        if (!head.commit_window_nvdisplay(window)) [[unlikely]] {   // step 9
          head.window_write(window, DC_WIN_CORE_WINDOWGROUP_SET_CONTROL, (control & ~ow::OWNER_MASK) | ow::OWNER(kWindowUnowned));
          __atomic_store_n(&owners_[window], kWindowUnowned, __ATOMIC_RELEASE);
          group_put(window);
          error = E::kEtimedout;
        }
      }
    }
  }
  if (error != 0) [[unlikely]] {
    parent->power_put();
    return error;
  }
  head.commit_hub();
  return 0;
}

void NvTegraDisplayHub::release(NvTegraDc& head, uint32_t window) {
  if (window >= kHubWindowGroups) [[unlikely]] return;
  NvTegraDc* parent = heads_[tables::kWindowGroupHead[window]];
  {
    kernel::ScopedMutex guard(mutex_);
    if (owners_[window] != head.pipe()) [[unlikely]] return;
    namespace ow = DC_WIN_CORE_WINDOWGROUP_SET_CONTROL_;
    const uint32_t control = head.window_read(window, DC_WIN_CORE_WINDOWGROUP_SET_CONTROL);
    head.window_write(window, DC_WIN_CORE_WINDOWGROUP_SET_CONTROL, (control & ~ow::OWNER_MASK) | ow::OWNER(kWindowUnowned));
    __atomic_store_n(&owners_[window], kWindowUnowned, __ATOMIC_RELEASE);
    group_put(window);
  }
  if (parent) parent->power_put();
}

}  // namespace hardware::nv_tegra
