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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"

namespace hardware::nv_tegra {

namespace {
constexpr StringView kClock = "host1x";
constexpr StringView kResetMc = "mc";
constexpr StringView kResetHost1x = "host1x";
constexpr uint32_t kCtxswTimeoutCfg = 0xff;   // Tegra20 auto-ack timeout (16)
}  // namespace

driver::ResourceStatus NvTegraHost1x::allowed(driver::ResourceStatus status) {
  // A clock or reset the platform cannot switch (firmware-owned, BPMP) is taken to be as the firmware left it, and said so in the status.
  if (status == driver::ResourceStatus::Unsupported) {
    power_left_to_firmware_ = true;
    return driver::ResourceStatus::Ok;
  }
  return status;
}

bool NvTegraHost1x::fail(const char* step, driver::ResourceStatus status) {
  failed_step_ = step;
  resource_status_ = status;
  return false;
}

driver::ResourceStatus NvTegraHost1x::power_up() {
  driver::IResourceControl* resources = config_.resources;
  if (!resources) {
    power_left_to_firmware_ = true;
    return driver::ResourceStatus::Ok;
  }
  const driver::PlatformDevice& device = *config_.device;
  driver::ResourceStatus status = allowed(resources->clock_enable(device, kClock));
  if (status != driver::ResourceStatus::Ok) [[unlikely]] {
    (void)fail("clock host1x", status);
    return status;
  }
  status = allowed(resources->reset_release(device, kResetMc));
  if (status != driver::ResourceStatus::Ok) [[unlikely]] {
    (void)fail("reset mc", status);
    (void)resources->clock_disable(device, kClock);
    return status;
  }
  status = allowed(resources->reset_release(device, kResetHost1x));
  if (status != driver::ResourceStatus::Ok) [[unlikely]] {
    (void)fail("reset host1x", status);
    if (!config_.soc->skip_reset_assert) (void)resources->reset_assert(device, kResetMc);
    (void)resources->clock_disable(device, kClock);
    return status;
  }
  return driver::ResourceStatus::Ok;
}

void NvTegraHost1x::power_down() {
  driver::IResourceControl* resources = config_.resources;
  if (!resources) return;
  const driver::PlatformDevice& device = *config_.device;
  // Tegra186: the resets are never asserted (16).
  if (!config_.soc->skip_reset_assert) {
    (void)resources->reset_assert(device, kResetHost1x);
    (void)resources->reset_assert(device, kResetMc);
  }
  config_.time->delay_us(kResetSettleUs);
  (void)resources->clock_disable(device, kClock);
}

bool NvTegraHost1x::program_tables() {
  driver::IRegisterSpace* hypervisor = config_.hypervisor;
  // Step 2: HW08+ VM tables (every guest may use every entry), HW06+ stream-ID override table; only with the hypervisor aperture.
  if (hypervisor && config_.soc->has_common()) {
    for (uint32_t i = 0; i < kVmStreamIdEntries; ++i) hypervisor->write32(kVmStreamIdTable + 4 * i, 0xff);
    for (uint32_t i = 0; i < kVmClassIdEntries; ++i) hypervisor->write32(kVmClassIdTable + 4 * i, 0xff);
    for (uint32_t i = 0; i < kVmMmioEntries; ++i) hypervisor->write32(kVmMmioTable + 4 * i, 0x1);
  }
  if (hypervisor && config_.soc->wide()) {
    for (const tables::StreamIdOverride& entry : config_.soc->stream_ids) {
      hypervisor->write32(entry.base, entry.offset);
      hypervisor->write32(entry.base + 4, entry.limit);
    }
  }
  // Step 3: HW01-05 sync block timeouts and the microsecond clock.
  if (!config_.soc->wide()) {
    const uint64_t hertz = config_.resources ? config_.resources->clock_rate(*config_.device, kClock) : 0;
    if (hertz == 0) [[unlikely]] return fail("host1x clock rate unknown", driver::ResourceStatus::NotFound);
    driver::IRegisterSpace& main = *config_.main;
    main.write32(layout_.ip_busy_timeout, 0);
    main.write32(layout_.ctxsw_timeout_cfg, kCtxswTimeoutCfg);
    main.write32(layout_.usec_clk, static_cast<uint32_t>((hertz + 999'999) / 1'000'000));
  }
  return true;
}

NvTegraHost1x::StartError NvTegraHost1x::start(const Config& config) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return StartError::None;
  failed_step_ = "";
  resource_status_ = driver::ResourceStatus::Ok;
  power_left_to_firmware_ = false;
  if (!config.device || !config.soc || !config.main || !config.time || !config.allocator || config.line_count > kMaxSyncpointLines) [[unlikely]] {
    failed_step_ = "bad configuration";
    return StartError::BadConfig;
  }
  config_ = config;
  if (!config_.soc->wide()) config_.hypervisor = nullptr;
  if (!config_.soc->has_common()) config_.common = nullptr;
  layout_ = host1x_layout(*config_.soc);
  const uint32_t channels = config_.soc->channels;
  if (config_.channel_count == 0 && config_.first_channel == 0) config_.channel_count = channels;
  if (config_.syncpoint_count == 0 && config_.first_syncpoint == 0) config_.syncpoint_count = config_.soc->syncpoints;
  if (config_.first_channel > channels || config_.channel_count > channels - config_.first_channel || config_.channel_count == 0 ||
      config_.main->length() < host1x_main_bytes(*config_.soc)) [[unlikely]] {
    failed_step_ = "bad configuration";
    return StartError::BadConfig;
  }
  channel_count_ = config_.channel_count;
  NvTegraSyncpoints::Config sync;
  sync.soc = config_.soc;
  sync.sync = config_.main;
  sync.hypervisor = config_.hypervisor;
  sync.first = config_.first_syncpoint;
  sync.count = config_.syncpoint_count;
  sync.lines = config_.line_count ? config_.line_count : 1;
  if (!syncpoints_.configure(sync)) [[unlikely]] {
    failed_step_ = "bad configuration";
    return StartError::BadConfig;
  }
  // The channel objects of this OS's range, made once: they stay where they are while the device runs (the work routines walk them unlocked).
  for (uint32_t n = 0; n < channel_count_; ++n) {
    const uint32_t index = config_.first_channel + n;
    channels_[index] = UniquePointer<NvTegraChannel>::make(*config_.allocator);
    channel_used_[index] = false;
    if (!channels_[index]) [[unlikely]] {
      for (UniquePointer<NvTegraChannel>& channel : channels_) channel = UniquePointer<NvTegraChannel>();
      failed_step_ = "out of memory";
      return StartError::OutOfMemory;
    }
  }
  const driver::ResourceStatus power = power_up();
  if (power != driver::ResourceStatus::Ok) [[unlikely]] {
    for (UniquePointer<NvTegraChannel>& channel : channels_) channel = UniquePointer<NvTegraChannel>();
    return StartError::NoPower;
  }
  if (!program_tables()) [[unlikely]] {
    power_down();
    for (UniquePointer<NvTegraChannel>& channel : channels_) channel = UniquePointer<NvTegraChannel>();
    return StartError::ClockRate;
  }
  // Tegra186 programs a per-channel MLOCK timeout when it owns the engines (5.2): taken here as owning the hypervisor aperture.
  mlock_timeout_ = 0;
  if (layout_.ch_mlock_timeout != kNoRegister && config_.hypervisor && config_.resources) {
    const uint64_t khz = config_.resources->clock_rate(*config_.device, kClock) / 1000;
    const uint64_t timeout = khz * kMlockTimeoutMs;
    mlock_timeout_ = timeout > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(timeout);
  }
  syncpoints_.initialize_hardware();
  // Step 7: the syncpoint lines.
  attached_lines_ = 0;
  for (uint32_t i = 0; i < config_.line_count; ++i) {
    line_contexts_[i] = LineContext{this, i};
    const Line& line = config_.lines[i];
    line_attached_[i] = config_.interrupts && config_.interrupts->attach(line.number, line.level, line.active_high, &line_routine, &line_contexts_[i], "host1x");
    attached_lines_ += line_attached_[i];
  }
  (void)work_.start("host1x", &work_routine, this);   // (false: the routine runs only from poll())
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "host1x");
  return StartError::None;
}

void NvTegraHost1x::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  for (uint32_t i = 0; i < config_.line_count; ++i) {
    if (!line_attached_[i]) continue;
    config_.interrupts->detach(config_.lines[i].number, &line_routine, &line_contexts_[i]);
    line_attached_[i] = false;
  }
  attached_lines_ = 0;
  work_.stop();
  // (only now: the work routine walks the channels)
  for (uint32_t i = 0; i < kMaxChannels; ++i) {
    if (!channels_[i]) continue;
    channels_[i]->stop(0);
    channels_[i] = UniquePointer<NvTegraChannel>();
    channel_used_[i] = false;
  }
  if (!suspended_) {
    syncpoints_.save();   // (every threshold interrupt off)
    power_down();
  }
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
}

bool NvTegraHost1x::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) return true;
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);   // no new channels; submit fails on paused channels below
  uint64_t waited = 0;
  for (;;) {
    bool idle = true;
    for (const UniquePointer<NvTegraChannel>& channel : channels_) {
      if (channel && channel->running()) {
        channel->poll();
        idle &= channel->idle();
      }
    }
    if (idle) break;
    if (waited >= kSuspendDrainUs) [[unlikely]] {
      __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
      return false;
    }
    if (!threaded() || !interrupt_driven()) (void)work_.pump();
    config_.time->delay_us(1000);
    waited += 1000;
  }
  for (const UniquePointer<NvTegraChannel>& channel : channels_) {
    if (channel && channel->running()) channel->pause();
  }
  syncpoints_.save();   // interrupts off, values saved
  power_down();
  return true;
}

bool NvTegraHost1x::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !suspended_) return true;
  if (power_up() != driver::ResourceStatus::Ok) [[unlikely]] return false;
  if (!program_tables()) [[unlikely]] {
    power_down();
    return false;
  }
  syncpoints_.restore();
  for (const UniquePointer<NvTegraChannel>& channel : channels_) {
    if (channel && channel->running()) channel->restart();
  }
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  return true;
}

NvTegraChannel* NvTegraHost1x::acquire_channel() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) [[unlikely]] return nullptr;
  for (uint32_t n = 0; n < channel_count_; ++n) {
    const uint32_t index = config_.first_channel + n;
    if (channel_used_[index] || !channels_[index]) continue;
    NvTegraChannel::Config channel;
    channel.soc = config_.soc;
    channel.index = index;
    channel.main = config_.main;
    channel.hypervisor = config_.hypervisor;
    channel.common = config_.common;
    channel.syncpoints = &syncpoints_;
    channel.time = config_.time;
    channel.sync_mutex = &sync_mutex_;
    channel.host1x_stream_id = config_.stream_id;
    channel.mlock_timeout = mlock_timeout_;
    if (!channels_[index]->start(channel, *config_.allocator)) [[unlikely]] return nullptr;   // (out of device memory)
    channel_used_[index] = true;
    return channels_[index].get();
  }
  return nullptr;
}

void NvTegraHost1x::release_channel(NvTegraChannel* channel) {
  if (!channel) return;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t index = channel->index();
  if (index >= kMaxChannels || channels_[index].get() != channel) [[unlikely]] return;
  channel->stop(kDefaultJobTimeoutUs);
  channel_used_[index] = false;
}

NvTegraChannel* NvTegraHost1x::channel(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  return index < kMaxChannels && channel_used_[index] ? channels_[index].get() : nullptr;
}

Optional<NvTegraMlockOwner> NvTegraHost1x::mlock_owner(uint32_t n) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_ || layout_.mlock_owner_base == kNoRegister || n >= config_.soc->mlocks) [[unlikely]] return Optional<NvTegraMlockOwner>();
  const uint32_t value = config_.main->read32(layout_.mlock_owner(n));
  NvTegraMlockOwner owner;
  owner.channel_owns = (value & kMlockOwnerChOwns) != 0;
  owner.cpu_owns = (value & kMlockOwnerCpuOwns) != 0;
  owner.channel = (value & kMlockOwnerChidMask) >> kMlockOwnerChidShift;
  return owner;
}

bool NvTegraHost1x::cpu_acquire_mlock(uint32_t n) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_ || layout_.mlock_base == kNoRegister || n >= config_.soc->mlocks) [[unlikely]] return false;
  return config_.main->read32(layout_.mlock(n)) == 0;
}

bool NvTegraHost1x::cpu_release_mlock(uint32_t n) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_ || layout_.mlock_base == kNoRegister || n >= config_.soc->mlocks) [[unlikely]] return false;
  if ((config_.main->read32(layout_.mlock_owner(n)) & kMlockOwnerCpuOwns) == 0) [[unlikely]] return false;
  config_.main->write32(layout_.mlock(n), 0);
  return true;
}

Optional<uint32_t> NvTegraHost1x::allocate_syncpoint() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return Optional<uint32_t>();
  return syncpoints_.allocate();
}

void NvTegraHost1x::free_syncpoint(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) syncpoints_.free(id);
}

Optional<uint32_t> NvTegraHost1x::allocate_syncpoint_base() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || config_.soc->wide()) [[unlikely]] return Optional<uint32_t>();
  return syncpoints_.allocate_base();
}

void NvTegraHost1x::free_syncpoint_base(uint32_t base) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) syncpoints_.free_base(base);
}

void NvTegraHost1x::release_vblank_syncpoint(uint32_t pipe) {
  kernel::ScopedMutex guard(mutex_);
  syncpoints_.release_vblank_reservation(pipe);
}

driver::FenceStatus NvTegraHost1x::wait_syncpoint(uint32_t id, uint32_t threshold, uint64_t timeout_us, uint32_t* value) {
  if (!started() || !syncpoints_.owns(id)) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  constexpr uint64_t kSlice = 100;
  for (;;) {
    const uint32_t current = syncpoints_.read(id);
    if (value) *value = current;
    if (syncpoint_reached(current, threshold)) return driver::FenceStatus::Done;
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    if (needs_pump()) poll();
    const uint64_t slice = timeout_us - waited < kSlice ? timeout_us - waited : kSlice;
    config_.time->delay_us(slice);
    waited += slice;
  }
}

bool NvTegraHost1x::line_routine(void* context) {
  const LineContext* line = static_cast<const LineContext*>(context);
  NvTegraHost1x* host = line->host;
  if (!host->syncpoints_.service_line(line->line)) return false;   // (not this OS's: the line may be shared)
  host->work_.signal();
  return true;
}

void NvTegraHost1x::update_channels() {
  bool fired = false;
  for (uint32_t word = 0; word < syncpoints_.words(); ++word) fired |= syncpoints_.take_pending(word) != 0;
  (void)fired;   // (every channel is updated either way: a threshold may also have been passed while it was being armed)
  for (uint32_t i = 0; i < kMaxChannels; ++i) {
    NvTegraChannel* channel = channels_[i].get();
    if (channel && channel->running()) channel->update();
  }
}

void NvTegraHost1x::work_routine(void* context) { static_cast<NvTegraHost1x*>(context)->update_channels(); }

void NvTegraHost1x::poll() {
  // Skipped while start, stop, suspend or resume holds the device (the registers may be unpowered): the callers poll again.
  if (!mutex_.try_lock()) return;
  if (started_ && !suspended_) poll_locked();
  mutex_.unlock();
}

void NvTegraHost1x::poll_locked() {
  // Without an attached line, the lines' work is done here.
  if (attached_lines_ != config_.line_count || config_.line_count == 0) (void)syncpoints_.service_all();
  (void)work_.pump();
  for (uint32_t i = 0; i < kMaxChannels; ++i) {
    NvTegraChannel* channel = channels_[i].get();
    if (channel && channel->running()) channel->poll();
  }
  update_channels();
}

void NvTegraHost1x::housekeeping_main(void* context) {
  NvTegraHost1x* host = static_cast<NvTegraHost1x*>(context);
  while (!__atomic_load_n(&host->stopping_, __ATOMIC_ACQUIRE)) {
    host->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

}  // namespace hardware::nv_tegra
