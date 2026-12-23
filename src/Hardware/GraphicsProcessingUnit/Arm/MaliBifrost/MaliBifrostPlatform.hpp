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

// The system-on-chip side of a Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md sections 1 "Device-tree compatibles", 4, 7 steps 1 to 5 and 15 "Runtime
// PM"): what each compatible asks for, the bring-up order of power domains, reset, clocks and supplies through driver::IResourceControl, the clock and
// reset handling of runtime and system suspend, and the device-tree values the device needs (the three lines, `dma-coherent`, the kbase quirk
// properties).
//
//   const SocQuirks* quirks = soc_quirks(node);                 // nullptr: not a compatible of this unit
//   MaliBifrostPlatform platform(resources, node, *quirks);
//   if (platform.bring_up() != PlatformError::None) ...          // platform.failed_step() and platform.failed_status() say where
//   ... device.start(config) with config.power = &platform ...
//   platform.tear_down();
//
// A resource the platform does not know (NotFound) or cannot switch (Unsupported) is left as the firmware set it up; a timeout or a refusal fails the
// bring-up, and what was switched on is switched off again in the reverse order. Not synchronized: the device calls the power methods under its lock;
// bring_up() and tear_down() come from the unit's instance.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kMaxPowerDomains = 5;   // core0 to core4 (MT8192)

struct SocQuirks {
  StringView compatible;
  const StringView* power_domains = nullptr;   // the named list the tree must have exactly; nullptr: one optional, unnamed
  uint32_t power_domain_count = 0;
  bool sram_supply = false;                    // the old MT8183 binding: `mali` and `sram`, no DVFS
  bool runtime_clock_reset = false;            // Renesas, Allwinner H616: clocks off and reset asserted in runtime suspend
  bool system_clock_off = false;               // MT8183b, MT8186, MT8188, MT8192, MT8370: clocks and supply off in system suspend
  bool force_aarch64 = false;                  // MT8188, MT8192, MT8370
  bool amlogic_power_override = false;         // PWR_KEY then PWR_OVERRIDE1 = 0x00200FFF
};

// The compatibles of section 1, SoC strings first (they win over the generic string that follows them in a node).
ArrayView<const StringView> compatibles();
// The quirks of the most specific compatible of `node` this unit knows, or nullptr.
const SocQuirks* soc_quirks(const driver::PlatformDevice& node);

enum class PlatformError : uint8_t {
  None,
  PowerDomains,   // the tree's power-domain list does not match the compatible's
  Failed,         // a resource timed out or was refused (failed_step(), failed_status())
};

class MaliBifrostPlatform final : public IMaliBifrostPlatformPower {
 public:
  // `resources` may be null: everything is taken as the firmware set it up.
  MaliBifrostPlatform(driver::IResourceControl* resources, const driver::PlatformDevice& node, const SocQuirks& quirks)
      : resources_(resources), node_(node), quirks_(quirks) {}
  MaliBifrostPlatform(const MaliBifrostPlatform&) = delete;
  MaliBifrostPlatform& operator=(const MaliBifrostPlatform&) = delete;

  // Section 7 steps 1 to 4: power domains, reset released, the core clock then `bus` and `bus_ace`, the supplies.
  [[nodiscard]] PlatformError bring_up();
  // The reverse: supplies, clocks, reset asserted, domains off. Only what bring_up() switched on.
  void tear_down();
  const char* failed_step() const { return failed_step_; }
  driver::ResourceStatus failed_status() const { return failed_status_; }
  // Resources left to the firmware (NotFound or Unsupported) during bring_up().
  uint32_t left_to_firmware() const { return left_to_firmware_; }

  // --- IMaliBifrostPlatformPower (section 15 "Runtime PM")
  void runtime_suspend() override;
  [[nodiscard]] bool runtime_resume() override;
  void system_suspend() override;
  [[nodiscard]] bool system_resume() override;

  uint32_t clocks_on() const { return clock_count_ * clocks_enabled_; }

 private:
  enum class Kind : uint8_t { Domain, Reset, Clock, Supply };
  struct Step {
    Kind kind;
    StringView name;
  };
  // Runs one enable. Ok, or a status the bring-up tolerates, is true (`*taken`: the resource was really switched).
  [[nodiscard]] bool enable(const Step& step, bool* taken);
  void disable(const Step& step);
  [[nodiscard]] bool clocks_enable();
  void clocks_disable();
  [[nodiscard]] bool supplies_enable();
  void supplies_disable();

  driver::IResourceControl* resources_;
  const driver::PlatformDevice& node_;
  const SocQuirks& quirks_;
  StringView domains_[kMaxPowerDomains];
  bool domain_taken_[kMaxPowerDomains] = {};
  uint32_t domain_count_ = 0;
  StringView reset_;
  bool has_reset_ = false, reset_taken_ = false;
  StringView clocks_[3];
  bool clock_taken_[3] = {};
  uint32_t clock_count_ = 0;
  StringView supplies_[2];
  bool supply_taken_[2] = {};
  uint32_t supply_count_ = 0;
  bool clocks_enabled_ = false, supplies_enabled_ = false, up_ = false;
  const char* failed_step_ = "";
  driver::ResourceStatus failed_status_ = driver::ResourceStatus::Ok;
  uint32_t left_to_firmware_ = 0;
};

// What the device-tree node gives the device (section 4): the three lines (by name; a node without interrupt-names has them in the order job, mmu,
// gpu), `dma-coherent`, and the kbase properties (`quirks_gpu`, `quirks-sc`, `quirks-tiler`, `quirks-mmu`, `idvs-group-size`; Linux has none).
void read_node(const driver::IPlatformBus* bus, const driver::PlatformDevice& node, const SocQuirks& quirks, DeviceConfig* config);
// A device-tree u32 property (one big-endian cell); false if absent or not 4 bytes.
[[nodiscard]] bool read_u32_property(const driver::IPlatformBus& bus, const driver::PlatformDevice& node, StringView name, uint32_t* out);

}  // namespace hardware::mali_bifrost
