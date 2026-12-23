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

// The display hub of Tegra186/194 (docs/Hardware/Nvidia/Tegra.md 3.4, 4.2, 6.2, 7.3): its clocks and the "misc" reset (counted power), the window groups
// (a "wgrpN" reset per group with a use count; the head that powers each group, Tegra.Tables.md), and window ownership: assign() gives a window to a head
// and sets it up (line buffer, fetch meter, latency, pipe meter, memory pool, thread group, the 192 scaler coefficients, update and activate), release()
// gives it back. The hub has no registers of its own in these sequences: every window and hub register is reached through a head's DC aperture.
//
//   NvTegraDisplayHub hub;
//   hub.initialize(config);
//   hub.add_head(&dc0); hub.add_head(&dc1); hub.add_head(&dc2);   // before any head is powered
//   (the heads call get()/put() as they power up and down, and assign()/release() as their windows come and go)
//
// Thread safety: one mutex. assign() and release() are called by a head with its own mutex held and power the group's head before taking the hub's mutex
// (lock order in NvTegraDc.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

class NvTegraDc;

inline constexpr uint32_t kHubHeads = 3;
inline constexpr uint32_t kHubWindowGroups = 6;
inline constexpr uint32_t kWindowUnowned = 0xF;

class NvTegraDisplayHub {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;   // the hub node ("nvidia,tegra186-display" / "nvidia,tegra194-display")
    const NvTegraSocInfo* soc = nullptr;
    driver::IResourceControl* resources = nullptr;    // null: the power is the firmware's
    driver::ITimeSource* time = nullptr;
  };

  NvTegraDisplayHub() = default;
  NvTegraDisplayHub(const NvTegraDisplayHub&) = delete;
  NvTegraDisplayHub& operator=(const NvTegraDisplayHub&) = delete;

  // False when the SoC has no display hub.
  [[nodiscard]] bool initialize(const Config& config);
  // The head with pipe `head->pipe()`; false when that pipe is taken or out of range.
  [[nodiscard]] bool add_head(NvTegraDc* head);
  NvTegraDc* head(uint32_t pipe) const { return pipe < kHubHeads ? heads_[pipe] : nullptr; }

  // --- power (7.3 step 1 and runtime suspend), counted.
  [[nodiscard]] int get();
  void put();
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }

  // --- windows (7.3 steps 2-5). `head`'s mutex is held. -EBUSY when another head owns the window, -ENODEV when the group's head is missing, -ETIMEDOUT
  // when the update did not complete, -EIO when the group's reset refused.
  [[nodiscard]] int assign(NvTegraDc& head, uint32_t window);
  void release(NvTegraDc& head, uint32_t window);
  // The head the hub gave the window to (kWindowUnowned: none).
  uint32_t owner(uint32_t window) const { return window < kHubWindowGroups ? __atomic_load_n(&owners_[window], __ATOMIC_ACQUIRE) : kWindowUnowned; }
  uint32_t group_users(uint32_t group) const { return group < kHubWindowGroups ? group_users_[group] : 0; }
  const char* status() const { return status_.c_str(); }

 private:
  struct Undo {
    enum class Kind : uint8_t { ClockOff, ResetAssert } kind = Kind::ClockOff;
    const driver::PlatformDevice* device = nullptr;
    FixedString<16> name;
  };
  static constexpr uint32_t kMaxUndo = 8;

  // (mutex_ held)
  [[nodiscard]] int power_up();
  void power_down();
  [[nodiscard]] int clock_on(const driver::PlatformDevice& device, StringView name);
  [[nodiscard]] bool unwind(bool report);
  [[nodiscard]] int group_get(uint32_t group);
  void group_put(uint32_t group);
  void setup_window(NvTegraDc& head, uint32_t window);
  void fail(const char* step, StringView name, driver::ResourceStatus status);

  Config config_;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  NvTegraDc* heads_[kHubHeads] = {};
  uint32_t users_ = 0;
  bool powered_ = false;
  uint32_t group_users_[kHubWindowGroups] = {};
  uint32_t owners_[kHubWindowGroups] = {kWindowUnowned, kWindowUnowned, kWindowUnowned, kWindowUnowned, kWindowUnowned, kWindowUnowned};
  Undo undo_[kMaxUndo];
  uint32_t undo_count_ = 0;
  FixedString<96> status_;
};

}  // namespace hardware::nv_tegra
