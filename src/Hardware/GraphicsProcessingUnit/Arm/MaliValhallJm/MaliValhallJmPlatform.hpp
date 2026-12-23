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

// How a Mali Valhall JM GPU sits in its system-on-chip (docs/Hardware/Arm/MaliValhallJm.md sections 1 "Device-tree compatibles", 4, 7.1 steps 1 to
// 3, 7.2 step 5 and 15.2): the devicetree variants, the register window and the three named interrupt lines, the properties the driver reads, and the
// power domains, resets, clocks and supply switched on in the probe order of 7.1 (and off again in reverse).
//
//   const PlatformVariant* variant = variant_for(device);          // null: not a v9 job-manager Mali
//   GpuLines lines;  if (!find_lines(device, &lines)) ...           // `job`, `mmu`, `gpu`
//   MaliValhallJmPlatformPower power(services.resources, device, *variant);
//   if (power.power_up() != driver::ResourceStatus::Ok) ...         // power.failed_step() says where; everything is off again
//
// A resource the platform answers `Unsupported` for (or every resource, when no platform resource control is lent) is taken to be as the firmware
// left it: power_up() goes on, and firmware_owned() lists the steps so that the instance can say so in its status. Any other failure undoes what was
// switched on, in reverse order.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_valhall_jm {

inline constexpr StringView kGenericCompatible = "arm,mali-valhall-jm";
inline constexpr uint64_t kMinWindowBytes = 16 * 1024;     // GPU control, job control and the MMU (4)
inline constexpr uint64_t kG78AeWindowBytes = 128 * 1024;  // G78AE: the partition-manager registers at 0x1FFC0..0x1FFE8 (4, 5.1)
inline constexpr uint32_t kMaxNamedPowerDomains = 5;

// One row of the devicetree table of section 1 (the v9 entries; the Allwinner and Renesas rows are Bifrost GPUs and are not matched here).
struct PlatformVariant {
  StringView compatible;
  StringView power_domains[kMaxNamedPowerDomains];   // named domains, attached by name; none: at most one, unnamed
  uint8_t power_domain_count = 0;
  bool system_suspend_clocks_off = false;            // MediaTek: clocks off and the regulator off in system suspend (15.2)
  bool force_aarch64_page_tables = false;            // MediaTek: the AArch64 page-table format instead of Mali LPAE (16)
  StringView supply;                                 // the regulator supply name ("mali")
};

// The table, generic entry first.
ArrayView<const PlatformVariant> platform_variants();
// The variant of the device's most specific compatible that the table lists; null when none is listed.
const PlatformVariant* variant_for(const driver::PlatformDevice& device);

// The register window (4): the first `reg` entry. Null when there is none or it is smaller than 16 KiB.
const driver::PlatformRange* register_window(const driver::PlatformDevice& device);

// The three level interrupts of section 4, looked up by name. A tree without `interrupt-names` that lists exactly three gives them in the binding's
// order (job, mmu, gpu).
struct GpuLine {
  uint32_t number = 0;
  bool level = true, active_high = true;
};
struct GpuLines {
  GpuLine job, mmu, gpu;
};
[[nodiscard]] bool find_lines(const driver::PlatformDevice& device, GpuLines* lines);

// The properties of the GPU node the driver reads (7.2 step 5, 16): `dma-coherent`, `system-coherency`, `idvs-group-size`, the kbase quirk
// overrides `quirks-gpu` (JM_CONFIG), `quirks-sc`, `quirks-tiler`, `quirks-mmu`, and whether an `operating-points-v2` table is given.
struct DeviceTreeOptions {
  bool dma_coherent = false;
  Optional<uint32_t> system_coherency;
  Optional<uint32_t> idvs_group_size;
  Optional<uint32_t> quirks_gpu, quirks_sc, quirks_tiler, quirks_mmu;
  bool has_opp_table = false;
};
// `bus` may be null (no properties: every option at its default). A property of the wrong size is ignored, as if absent.
DeviceTreeOptions read_options(const driver::IPlatformBus* bus, const driver::PlatformDevice& device);

// The steps of 7.1 (1 to 3), in order.
enum class PlatformStep : uint8_t { None, PowerDomain, Reset, CoreClock, BusClock, BusAceClock, Supply };
const char* platform_step_name(PlatformStep step);
constexpr uint32_t platform_step_bit(PlatformStep step) { return 1u << static_cast<uint32_t>(step); }

class MaliValhallJmPlatformPower {
 public:
  // `resources` may be null: nothing is switched and every step counts as left to the firmware.
  MaliValhallJmPlatformPower(driver::IResourceControl* resources, const driver::PlatformDevice& device, const PlatformVariant& variant);
  MaliValhallJmPlatformPower(const MaliValhallJmPlatformPower&) = delete;
  MaliValhallJmPlatformPower& operator=(const MaliValhallJmPlatformPower&) = delete;
  ~MaliValhallJmPlatformPower() { power_down(); }

  // 7.1 steps 1 to 3: the power domains (by name when the variant names several), every reset released, the core clock (the first clock), the optional
  // `bus` and `bus_ace` clocks, the supply. Not Ok: failed_step() and failed_status() say where, and everything switched on is off again.
  [[nodiscard]] driver::ResourceStatus power_up();
  // The reverse of power_up(): supply off, clocks off, resets asserted, power domains off. Only what power_up() switched on.
  void power_down();
  bool powered() const { return powered_; }

  // System suspend on the variants that ask for it (15.2): the clocks off and the regulator off; resume() switches them on again (supply first).
  // Nothing on the other variants.
  [[nodiscard]] driver::ResourceStatus suspend();
  [[nodiscard]] driver::ResourceStatus resume();

  PlatformStep failed_step() const { return failed_step_; }
  driver::ResourceStatus failed_status() const { return failed_status_; }
  // The steps answered `Unsupported` (or all of them without resource control): left as the firmware set them. Bits of platform_step_bit().
  uint32_t firmware_owned() const { return firmware_owned_; }

 private:
  static constexpr uint32_t kMaxSwitched = 24;
  enum class Kind : uint8_t { Domain, Reset, Clock, Supply };
  struct Switched {
    Kind kind = Kind::Domain;
    StringView name;
    PlatformStep step = PlatformStep::None;
  };
  // Runs one enable; Ok and Unsupported go on (Unsupported is not undone), anything else is the failure.
  [[nodiscard]] bool enable(Kind kind, StringView name, PlatformStep step);
  [[nodiscard]] driver::ResourceStatus call_on(Kind kind, StringView name);
  void call_off(Kind kind, StringView name);
  void undo_from(uint32_t count);

  driver::IResourceControl* resources_;
  const driver::PlatformDevice& device_;
  const PlatformVariant& variant_;
  Switched switched_[kMaxSwitched];
  uint32_t switched_count_ = 0;
  PlatformStep failed_step_ = PlatformStep::None;
  driver::ResourceStatus failed_status_ = driver::ResourceStatus::Ok;
  uint32_t firmware_owned_ = 0;
  bool powered_ = false;
  bool suspended_ = false;
};

}  // namespace hardware::mali_valhall_jm
