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

// host1x as a device (docs/Hardware/Nvidia/Tegra.md 4.1, 7.1, 14.1, 15.1): power, the VM and stream-ID tables, the sync block, the syncpoints and
// their interrupt lines, the channels, runtime suspend and resume.
//
//   NvTegraHost1x host1x;
//   if (host1x.start(config) != NvTegraHost1x::StartError::None) ...      // failed_step() says where; nothing is left on
//   NvTegraChannel* channel = host1x.acquire_channel();                    // started on first use
//   Optional<uint32_t> syncpoint = host1x.allocate_syncpoint();
//   ... channel->submit(job, &handle); channel->wait(handle, timeout, host1x.needs_pump()); ...
//   host1x.release_channel(channel);  host1x.free_syncpoint(id);
//
// Who does the work: the syncpoint lines' fast routines disable and clear what fired and signal a driver::DeferredWork, whose thread updates every
// channel (completions, the next threshold); a housekeeping thread checks the job timeouts every 10 ms. Where no thread can be started or no line
// was attached, poll() does all of it, and the waits call it (needs_pump()).
//
// Lock order: the device's mutex (start, stop, suspend, resume, channel and syncpoint allocation) -> a channel's mutex -> the sync mutex -> a fence
// timeline's mutex. The fast routines take none.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSyncpoints.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

inline constexpr uint64_t kHousekeepingUs = 10'000;
inline constexpr uint64_t kSuspendDrainUs = 1'000'000;
inline constexpr uint64_t kResetSettleUs = 1'000;   // "wait 1-2 ms" after asserting the reset (7.1)

// MLOCK_OWNER(n) decoded (HW01-05, 5.2).
struct NvTegraMlockOwner {
  bool channel_owns = false;
  bool cpu_owns = false;
  uint32_t channel = 0;
};

class NvTegraHost1x {
 public:
  struct Line {
    uint32_t number = 0;
    bool level = true, active_high = true;
  };
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    driver::IRegisterSpace* main = nullptr;         // the single aperture (HW01-05) or "vm" (HW06+)
    driver::IRegisterSpace* hypervisor = nullptr;   // HW06+, null when the OS is a guest without it
    driver::IRegisterSpace* common = nullptr;       // HW08+
    driver::IResourceControl* resources = nullptr;  // null: clocks and resets are taken to be as the firmware left them
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;  // null: polled
    allocators::IAllocator* allocator = nullptr;
    uint32_t first_channel = 0, channel_count = 0;          // `nvidia,channels` (0 count: all of them)
    uint32_t first_syncpoint = 0, syncpoint_count = 0;      // `nvidia,syncpoints`
    Line lines[kMaxSyncpointLines];
    uint32_t line_count = 0;
    uint32_t stream_id = kStreamIdBypass;           // HW06+: host1x's own stream ID (from `iommus`), else the bypass ID
  };
  enum class StartError : uint8_t { None, BadConfig, NoPower, ClockRate, OutOfMemory };

  NvTegraHost1x() = default;
  ~NvTegraHost1x() { stop(); }
  NvTegraHost1x(const NvTegraHost1x&) = delete;
  NvTegraHost1x& operator=(const NvTegraHost1x&) = delete;

  [[nodiscard]] StartError start(const Config& config);
  // Stops every channel (failing what is queued), gives the lines back, asserts the resets (not Tegra186) and stops the clock. Idempotent.
  void stop();
  bool started() const { return __atomic_load_n(&started_, __ATOMIC_ACQUIRE); }
  // Why start() failed: the step ("clock host1x", "reset mc", ...) and what the resource control said.
  const char* failed_step() const { return failed_step_; }
  driver::ResourceStatus resource_status() const { return resource_status_; }
  // Some clock or reset could not be switched (Unsupported, or no resource control) and is taken to be as the firmware left it.
  bool power_left_to_firmware() const { return power_left_to_firmware_; }

  // --- runtime power (7.1 "Runtime suspend" / 15.1)
  // No new jobs; waits up to 1 s for the channels to drain; then the interrupts off, the syncpoints saved, the reset asserted, the clock off. False
  // (and everything as it was) when a channel did not drain.
  [[nodiscard]] bool suspend();
  // Clock on, reset released, the VM tables, the sync block, the syncpoints restored, the channels' DMA started again, the interrupts. False: the
  // power did not come back (the device stays suspended).
  [[nodiscard]] bool resume();
  bool suspended() const { return __atomic_load_n(&suspended_, __ATOMIC_ACQUIRE); }

  // --- channels and syncpoints
  // A free channel of this OS's range, started (its push buffer allocated); null when none is free, memory ran out, or the device is suspended.
  NvTegraChannel* acquire_channel();
  void release_channel(NvTegraChannel* channel);
  [[nodiscard]] Optional<uint32_t> allocate_syncpoint();
  void free_syncpoint(uint32_t id);
  // HW01-05 syncpoint bases (WAIT_SYNCPT_BASE / LOAD_SYNCPT_BASE); empty when none is free or the revision has none.
  [[nodiscard]] Optional<uint32_t> allocate_syncpoint_base();
  void free_syncpoint_base(uint32_t base);
  // HW01/02: DC `pipe` was reset; its vblank syncpoint may be handed out.
  void release_vblank_syncpoint(uint32_t pipe);
  NvTegraSyncpoints& syncpoints() { return syncpoints_; }
  // Waits until syncpoint `id` reaches `threshold` (SYNCPOINT_WAIT). TimedOut when `timeout_us` runs out; `value` gets the last value read.
  [[nodiscard]] driver::FenceStatus wait_syncpoint(uint32_t id, uint32_t threshold, uint64_t timeout_us, uint32_t* value);

  // Completions, timeouts and the syncpoint interrupts, done in the caller. Safe from any thread; does nothing while start, stop, suspend or resume
  // runs, or while the device is suspended.
  void poll();
  // Waits must call poll() themselves: no thread does the work, or a line could not be attached.
  bool needs_pump() const { return !threaded() || !interrupt_driven(); }
  bool threaded() const { return housekeeping_ != nullptr && work_.threaded(); }
  bool interrupt_driven() const { return attached_lines_ != 0 && attached_lines_ == config_.line_count; }
  uint32_t channel_count() const { return channel_count_; }
  uint32_t first_channel() const { return config_.first_channel; }
  const NvTegraSocInfo* soc() const { return config_.soc; }
  NvTegraChannel* channel(uint32_t index);   // a started channel by its hardware number (null otherwise)

  // --- MLOCKs (5.2). HW01-05: MLOCK(n) and MLOCK_OWNER(n) in the sync block; empty / false on later revisions, for an MLOCK past the SoC's count,
  // or while the device is stopped or suspended.
  [[nodiscard]] Optional<NvTegraMlockOwner> mlock_owner(uint32_t n);
  // Takes MLOCK n for the CPU: true when the read returned 0 (it is the CPU's now), false when someone holds it.
  [[nodiscard]] bool cpu_acquire_mlock(uint32_t n);
  // Gives back an MLOCK the CPU holds; false (nothing written) when MLOCK_OWNER does not say the CPU holds it.
  [[nodiscard]] bool cpu_release_mlock(uint32_t n);
  // Tegra186: the MLOCK_TIMEOUT every channel gets (host1x kHz x 16 ms); 0 when it is left alone (no hypervisor aperture, or the rate is unknown).
  uint32_t mlock_timeout() const { return mlock_timeout_; }

 private:
  struct LineContext {
    NvTegraHost1x* host = nullptr;
    uint32_t line = 0;
  };
  static bool line_routine(void* context);
  static void work_routine(void* context);
  static void housekeeping_main(void* context);

  [[nodiscard]] driver::ResourceStatus power_up();
  void power_down();
  [[nodiscard]] bool program_tables();   // 7.1 steps 2 and 3
  void update_channels();
  void poll_locked();
  bool fail(const char* step, driver::ResourceStatus status);
  [[nodiscard]] driver::ResourceStatus allowed(driver::ResourceStatus status);   // Unsupported -> Ok, noted

  Config config_;
  NvTegraHost1xLayout layout_;
  NvTegraSyncpoints syncpoints_;
  UniquePointer<NvTegraChannel> channels_[kMaxChannels];
  bool channel_used_[kMaxChannels] = {};
  uint32_t channel_count_ = 0;
  LineContext line_contexts_[kMaxSyncpointLines];
  uint32_t attached_lines_ = 0;
  bool line_attached_[kMaxSyncpointLines] = {};
  driver::DeferredWork work_;
  kernel::Thread* housekeeping_ = nullptr;
  kernel::Mutex mutex_;
  kernel::Mutex sync_mutex_;
  const char* failed_step_ = "";
  driver::ResourceStatus resource_status_ = driver::ResourceStatus::Ok;
  bool power_left_to_firmware_ = false;
  uint32_t mlock_timeout_ = 0;
  bool started_ = false;
  bool suspended_ = false;
  bool stopping_ = false;
};

}  // namespace hardware::nv_tegra
