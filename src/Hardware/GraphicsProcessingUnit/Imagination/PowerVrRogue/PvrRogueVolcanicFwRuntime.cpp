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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicRegisters.hpp"

namespace hardware::pvr_rogue {

using namespace vfwif;

namespace {
inline void full_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
inline void write_barrier() { __atomic_thread_fence(__ATOMIC_RELEASE); }
constexpr uint64_t kOsBankStride = 0x10000;   // Volcanic section 8: a virtualisation guest n kicks MTS_SCHEDULE + 0x10000 * n
}  // namespace

const char* volcanic_compat_name(VolcanicCompat result) {
  switch (result) {
    case VolcanicCompat::Ok: return "ok";
    case VolcanicCompat::NotUpdated: return "firmware did not fill the compatibility block";
    case VolcanicCompat::LayoutVersion: return "compatibility block layout version";
    case VolcanicCompat::DdkVersion: return "DDK version differs";
    case VolcanicCompat::DdkBuild: return "DDK build differs";
    case VolcanicCompat::BuildOptions: return "build options differ";
    case VolcanicCompat::Bvnc: return "firmware built for another core";
  }
  return "?";
}

uint32_t PvrRogueVolcanicFwRuntime::read_boot_stage() const { return registers_.read32(vreg::kScratch14); }

FwStatus PvrRogueVolcanicFwRuntime::wait_for_boot() {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  const uint64_t start = time_.now_us();
  for (;;) {
    poll_();
    if (objects_.sysinit().read(Sysinit::bFirmwareStarted) != 0) break;
    if (time_.now_us() - start >= kFirmwareBootTimeoutUs) [[unlikely]] {
      // One last look after the timeout, then the boot stage for the report (checklist step 7).
      if (objects_.sysinit().read(Sysinit::bFirmwareStarted) != 0) break;
      boot_stage_ = read_boot_stage();
      return FwStatus::TimedOut;
    }
    time_.delay_us(kBootPollUs);
  }
  boot_stage_ = read_boot_stage();
  for (uint32_t thread = 0; thread < kVolcanicMaxFwThreads; ++thread) last_counts_[thread] = interrupt_count(thread);
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return FwStatus::Ok;
}

VolcanicCompat PvrRogueVolcanicFwRuntime::check_compatibility(const VolcanicDriverBuild& build, const Bvnc& hardware) const {
  if (!objects_.created()) [[unlikely]] return VolcanicCompat::NotUpdated;
  const PvrRogueFwObject& osinit = objects_.osinit();
  const uint32_t checks = Osinit::sRGXCompChecks.offset;
  if (osinit.read8(checks + Compchecks::bUpdated.offset) == 0) [[unlikely]] return VolcanicCompat::NotUpdated;
  const uint32_t version = static_cast<uint32_t>(RGXFWIF_COMPCHECKS_LAYOUT_VERSION);
  const uint32_t hw_block = checks + Compchecks::sHWBVNC.offset, fw_block = checks + Compchecks::sFWBVNC.offset;
  if (osinit.read32(fw_block + CompchecksBvnc::ui32LayoutVersion.offset) != version ||
      osinit.read32(hw_block + CompchecksBvnc::ui32LayoutVersion.offset) != version) [[unlikely]] {
    return VolcanicCompat::LayoutVersion;
  }
  const uint32_t options = osinit.read32(checks + Compchecks::ui32BuildOptions.offset);
  if (((options ^ build.options) & vopt::kStrict) != 0) [[unlikely]] return VolcanicCompat::BuildOptions;
  const bool open_source = (build.options & vopt::kOpenSource) != 0;
  const uint32_t ddk = open_source ? (uint32_t{build.open_source_major} << 16 | build.open_source_minor) : (uint32_t{build.ddk_major} << 16 | build.ddk_minor);
  if (osinit.read32(checks + Compchecks::ui32DDKVersion.offset) != ddk) [[unlikely]] return VolcanicCompat::DdkVersion;
  if (build.strict_build && osinit.read32(checks + Compchecks::ui32DDKBuild.offset) != build.ddk_build) [[unlikely]] return VolcanicCompat::DdkBuild;
  if (osinit.read64(fw_block + CompchecksBvnc::ui64BVNC.offset) != hardware.packed()) [[unlikely]] return VolcanicCompat::Bvnc;
  return VolcanicCompat::Ok;
}

bool PvrRogueVolcanicFwRuntime::reserve_slot(uint32_t* write_offset) {
  const PvrRogueFwObject& ctl = objects_.kccb_ctl();
  const uint32_t mask = vkccb::kSlots - 1;
  const uint64_t start = time_.now_us();
  for (uint32_t tries = 1;; ++tries) {
    const uint32_t write = ctl.read32(CcbCtl::ui32WriteOffset.offset) & mask;
    const uint32_t read = ctl.read32(CcbCtl::ui32ReadOffset.offset) & mask;
    if (((write + 1) & mask) != read) {
      *write_offset = write;
      return true;
    }
    if (tries >= kKccbBusyMinTries && time_.now_us() - start >= kKccbBusyTimeoutUs) [[unlikely]] return false;
    poll_();
    time_.delay_us(kKccbBusyRetryUs);
  }
}

FwStatus PvrRogueVolcanicFwRuntime::send(const VolcanicCommand& command, uint32_t* slot) {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  if (!running()) [[unlikely]] return FwStatus::NotRunning;
  kernel::ScopedMutex guard(kccb_mutex_);
  uint32_t write = 0;
  if (!reserve_slot(&write)) [[unlikely]] return FwStatus::Busy;
  if (!objects_.kccb().copy_in(uint64_t{write} * KccbCmd::kSize, command.bytes())) [[unlikely]] return FwStatus::BadSlot;
  objects_.kccb_rtn().write32(write * 4, 0);
  full_barrier();
  objects_.kccb_ctl().write32(CcbCtl::ui32WriteOffset.offset, (write + 1) & (vkccb::kSlots - 1));
  write_barrier();
  registers_.write32(static_cast<uint32_t>(vreg::kMtsSchedule + kOsBankStride * os_), 0);
  full_barrier();
  if (slot) *slot = write;
  return FwStatus::Ok;
}

FwStatus PvrRogueVolcanicFwRuntime::wait(uint32_t slot, uint64_t timeout_us, uint32_t* word) {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  if (slot >= vkccb::kSlots) [[unlikely]] return FwStatus::BadSlot;
  const uint64_t start = time_.now_us();
  for (;;) {
    poll_();
    const uint32_t value = objects_.kccb_rtn().read32(slot * 4);
    if (value & vkccb::kRtnExecuted) {
      if (word) *word = value;
      return FwStatus::Ok;
    }
    if (time_.now_us() - start >= timeout_us) [[unlikely]] break;
    time_.delay_us(kCommandPollUs);
  }
  const uint32_t value = objects_.kccb_rtn().read32(slot * 4);
  if (word) *word = value;
  return (value & vkccb::kRtnExecuted) ? FwStatus::Ok : FwStatus::TimedOut;
}

FwStatus PvrRogueVolcanicFwRuntime::send_and_wait(const VolcanicCommand& command, uint64_t timeout_us, uint32_t* word) {
  uint32_t slot = 0;
  const FwStatus status = send(command, &slot);
  if (status != FwStatus::Ok) [[unlikely]] return status;
  return wait(slot, timeout_us, word);
}

FwStatus PvrRogueVolcanicFwRuntime::flush_mmu(uint32_t flags) {
  const uint32_t volcanic = flags & kVolcanicMmuCacheFlags;
  if ((volcanic & ~static_cast<uint32_t>(RGXFWIF_MMUCACHEDATA_FLAGS_INTERRUPT)) == 0 || !running()) return FwStatus::Ok;
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  objects_.mmu_sync().write32(0, 0);
  return send_and_wait(volcanic_mmu_cache_command(volcanic, objects_.mmu_sync().fw_address(), 0), kCommandTimeoutUs);
}

FwStatus PvrRogueVolcanicFwRuntime::send_power(const VolcanicCommand& command) {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  objects_.power_sync().write32(0, 0);
  const FwStatus status = send_and_wait(command, kCommandTimeoutUs);
  if (status != FwStatus::Ok) [[unlikely]] return status;
  const uint64_t start = time_.now_us();
  for (;;) {
    poll_();
    if (objects_.power_sync().read32(0) != 0) return FwStatus::Ok;
    if (time_.now_us() - start >= kCommandTimeoutUs) [[unlikely]] break;
    time_.delay_us(kPowerSyncPollUs);
  }
  return objects_.power_sync().read32(0) != 0 ? FwStatus::Ok : FwStatus::TimedOut;
}

FwStatus PvrRogueVolcanicFwRuntime::request_power_off(bool forced) { return send_power(volcanic_power_off_command(forced)); }

FwStatus PvrRogueVolcanicFwRuntime::request_forced_idle(VolcanicForceIdle request) { return send_power(volcanic_force_idle_command(request)); }

FwStatus PvrRogueVolcanicFwRuntime::change_active_pm_latency(uint32_t ms, bool persistent) {
  if (!objects_.created()) [[unlikely]] return FwStatus::NotCreated;
  objects_.set_active_pm_latency(ms, persistent);
  if (!running()) return FwStatus::Ok;   // read at the next start
  return send_power(volcanic_apm_latency_command());
}

PvrRogueVolcanicFwRuntime::SpuChange PvrRogueVolcanicFwRuntime::change_spu_mask(uint32_t mask, uint32_t available_mask) {
  if (!objects_.created()) [[unlikely]] return SpuChange::Failed;
  const uint32_t available = available_mask & objects_.all_spu_mask();
  if (mask == 0 || (mask & ~available) != 0) [[unlikely]] return SpuChange::BadMask;
  const VolcanicPowState state = running() ? pow_state() : VolcanicPowState::Off;
  if (state != VolcanicPowState::Off && state != VolcanicPowState::ForcedIdle) [[unlikely]] return SpuChange::NotIdle;
  objects_.set_spu_state(mask);
  if (state == VolcanicPowState::Off) return SpuChange::Stored;
  const uint32_t rac = objects_.info().value(VValue::PowerIslandVersion) >= 3 ? objects_.all_rac_mask() : 0;
  return send_power(volcanic_pow_units_command(mask, rac)) == FwStatus::Ok ? SpuChange::Done : SpuChange::Failed;
}

bool PvrRogueVolcanicFwRuntime::kccb_empty() const {
  if (!objects_.created()) return true;
  const PvrRogueFwObject& ctl = objects_.kccb_ctl();
  return ctl.read32(CcbCtl::ui32WriteOffset.offset) == ctl.read32(CcbCtl::ui32ReadOffset.offset);
}

uint32_t PvrRogueVolcanicFwRuntime::kccb_commands_executed() const {
  return objects_.created() ? static_cast<uint32_t>(objects_.osdata().read(objects_.layout().osdata_kccb_executed)) : 0;
}

VolcanicPowState PvrRogueVolcanicFwRuntime::pow_state() const {
  return objects_.created() ? static_cast<VolcanicPowState>(objects_.sysdata().read(objects_.layout().sysdata_pow_state)) : VolcanicPowState::Off;
}

uint32_t PvrRogueVolcanicFwRuntime::interrupt_count(uint32_t thread) const {
  const VolcanicFwLayout& layout = objects_.layout();
  if (!objects_.created() || thread >= layout.threads) return 0;
  return objects_.osdata().read32(layout.osdata_interrupt_count.offset + thread * 4);
}

VolcanicInterruptSample PvrRogueVolcanicFwRuntime::on_interrupt(bool powered) {
  VolcanicInterruptSample sample;
  if (!powered || !objects_.created()) return sample;   // section 14 step 1: an unpowered GPU raised nothing
  const VolcanicInterrupt irq = volcanic_interrupt(registers_, objects_.info(), os_);
  sample.ours = irq.ours;
  sample.safety_events = irq.safety_events;
  if (irq.safety_events != 0) __atomic_or_fetch(&safety_pending_, irq.safety_events, __ATOMIC_ACQ_REL);
  // Step 3: the deferred work runs only when a firmware thread counted a new interrupt (or a safety event waits).
  bool changed = false;
  for (uint32_t thread = 0; thread < objects_.layout().threads; ++thread) {
    const uint32_t count = interrupt_count(thread);
    const uint32_t last = __atomic_load_n(&last_counts_[thread], __ATOMIC_RELAXED);
    changed |= count != last;
    if (count != last) __atomic_store_n(&last_counts_[thread], count, __ATOMIC_RELAXED);
  }
  sample.deferred = changed || pending_safety_events() != 0;
  return sample;
}

VolcanicResetReason PvrRogueVolcanicFwRuntime::handle_safety_events() {
  const uint32_t pending = __atomic_exchange_n(&safety_pending_, 0u, __ATOMIC_ACQ_REL);
  if (pending == 0 || !objects_.created()) return VolcanicResetReason::None;
  const bool powered = pow_state() != VolcanicPowState::Off;
  const VolcanicResetReason reason = volcanic_handle_safety_events(registers_, objects_.info(), pending, powered);
  if (reason != VolcanicResetReason::None) last_reason_ = reason;
  return reason;
}

uint32_t PvrRogueVolcanicFwRuntime::drain_fwccb(IVolcanicFwccbHandler& handler) {
  if (!objects_.created()) [[unlikely]] return 0;
  uint32_t handled = 0;
  kernel::ScopedMutex guard(fwccb_mutex_);
  const PvrRogueFwObject& ctl = objects_.fwccb_ctl();
  const uint32_t mask = vfwccb::kSlots - 1;
  // At most one ring's worth per call: a firmware that writes faster than the host reads is served on the next interrupt.
  for (uint32_t i = 0; i < vfwccb::kSlots; ++i) {
    const uint32_t read = ctl.read32(CcbCtl::ui32ReadOffset.offset) & mask;
    const uint32_t write = ctl.read32(CcbCtl::ui32WriteOffset.offset) & mask;
    if (read == write) break;
    VolcanicCommand command;
    if (!objects_.fwccb().copy_out(uint64_t{read} * FwccbCmd::kSize, command.bytes())) [[unlikely]] break;
    full_barrier();
    ctl.write32(CcbCtl::ui32ReadOffset.offset, (read + 1) & mask);
    if (!volcanic_has_magic(command.type())) [[unlikely]] {
      __atomic_add_fetch(&dropped_, 1u, __ATOMIC_RELAXED);
      continue;
    }
    handler.on_fwccb(command);
    ++handled;
  }
  return handled;
}

}  // namespace hardware::pvr_rogue
