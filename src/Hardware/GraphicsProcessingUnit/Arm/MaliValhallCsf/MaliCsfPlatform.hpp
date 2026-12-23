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

// The devicetree side of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md sections 1, 4, 7.1, 15.2, 16):
//
//   - describe_platform(): what the node gives the driver: which SoC (the compatibles of section 1), the one MMIO window and its doorbell
//     count, the `job`, `mmu` and `gpu` interrupts, which clocks and supplies it names, its power domains, `dma-coherent`, and the nvmem cell
//     `shader-present` (read through a ShaderPresentReader, since the OS has no nvmem service: a listed cell that cannot be read refuses the
//     device, because powering fused-off cores is not safe).
//   - MaliCsfResources: switching them through the platform's IResourceControl. attach() turns on every power domain, then the `mali` and `sram`
//     supplies (7.1 step 1: they stay on while the device exists); clocks_on() enables `core`, `stacks`, `coregroup` in that order (7.1 step 2,
//     15.2 resume step 1) and clocks_off() disables them in reverse (15.2 suspend step 7); detach() undoes attach() in reverse. Every failure
//     undoes the steps before it. A resource the platform answers Unsupported for is "left as the firmware set it": not counted as held, not
//     switched off again, and listed in assumed(). Without an IResourceControl (no Support unit for the SoC) every resource is assumed.
//
// Unit decisions where the binding leaves it open:
//   - A node whose interrupts carry no names but has at least three takes them in the binding's order: job, mmu, gpu.
//   - One unnamed clock is the `core` clock. One power domain is switched by the empty name (IResourceControl's "only power domain"); several
//     must all be named, else the node is refused (an unnamed one among several cannot be addressed).
//   - The nvmem cell is little-endian, 1 to 8 bytes (as the kernel's nvmem u64 read gives it on these Arm hosts); 0 is refused.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_csf {

// Section 1: the compatibles the unit binds to, most specific first. The generic fallback is matched alone too (panthor and tyr do).
inline constexpr StringView kCompatibleRk3588 = "rockchip,rk3588-mali";
inline constexpr StringView kCompatibleMt8196 = "mediatek,mt8196-mali";
inline constexpr StringView kCompatibleImx95 = "nxp,imx95-mali";
inline constexpr StringView kCompatibleGeneric = "arm,mali-valhall-csf";
inline constexpr StringView kCompatibles[] = {kCompatibleRk3588, kCompatibleMt8196, kCompatibleImx95, kCompatibleGeneric};

enum class Soc : uint8_t { Generic, Rk3588, Mt8196, Imx95 };
const char* soc_name(Soc soc);

enum class PlatformError : uint8_t {
  None,
  NotCompatible,             // none of the compatibles of section 1
  Disabled,                  // status is not "okay"
  NoRegisters,               // no register window
  WindowTooSmall,            // the window holds no doorbell page, or more than 64 (5.6)
  NoInterrupts,              // `job`, `mmu` or `gpu` missing
  NoCoreClock,               // no `core` clock (required by the binding)
  UnnamedPowerDomain,        // several power domains, one without a name
  ShaderPresentMissing,      // MT8196 without the nvmem cell it requires (section 1)
  ShaderPresentUnreadable,   // the cell is listed but could not be read (no reader, or the read failed)
  BadShaderPresent,          // the cell is empty, longer than 8 bytes, or reads 0
};
const char* platform_error_name(PlatformError error);

// Reads the nvmem cell `cell` of `device` into `out`; `*bytes` = its length. False when it cannot be read. The platform supplies it (none does today).
struct ShaderPresentReader {
  bool (*read)(void* context, const driver::PlatformDevice& device, StringView cell, ByteView out, uint32_t* bytes) = nullptr;
  void* context = nullptr;
};

struct PlatformDescription {
  Soc soc = Soc::Generic;
  uint64_t mmio_base = 0, mmio_bytes = 0;
  uint32_t doorbells = 0;                       // doorbell_count(mmio_bytes)
  driver::PlatformInterrupt job, mmu, gpu;
  bool dma_coherent = false;
  bool core_clock_named = false;                // `core` by name (else the node's only, unnamed clock)
  bool stacks_clock = false, coregroup_clock = false;
  bool mali_supply = false, sram_supply = false;
  uint32_t power_domains = 0;
  bool shader_present_cell = false;             // the node lists the nvmem cell
  uint64_t shader_present = 0;                  // its value (non-zero) when listed
  bool asn_hash_required() const { return soc == Soc::Mt8196; }   // section 16: ASN hash {0xB, 0xE, 0x0}
};

// `bus` (may be null: no `dma-coherent`, no nvmem cell) answers the raw properties. On an error `out` is only partly filled.
[[nodiscard]] PlatformError describe_platform(const driver::PlatformDevice& device, const driver::IPlatformBus* bus, ShaderPresentReader reader,
                                              PlatformDescription* out);
// Whether `list` (a devicetree string list: NUL-terminated strings back to back) holds `wanted`.
[[nodiscard]] bool string_list_contains(ConstByteView list, StringView wanted);

// Which resources are left as the firmware set them (assumed()).
inline constexpr uint32_t kAssumedPowerDomains = 1u << 0, kAssumedMaliSupply = 1u << 1, kAssumedSramSupply = 1u << 2, kAssumedCoreClock = 1u << 3,
                          kAssumedStacksClock = 1u << 4, kAssumedCoregroupClock = 1u << 5;

class MaliCsfResources {
 public:
  // `control` may be null. `device` and `description` must outlive this object.
  MaliCsfResources(driver::IResourceControl* control, const driver::PlatformDevice& device, const PlatformDescription& description)
      : control_(control), device_(device), description_(description) {}
  MaliCsfResources(const MaliCsfResources&) = delete;
  MaliCsfResources& operator=(const MaliCsfResources&) = delete;

  // Power domains (all, in the node's order), then `mali`, then `sram`. NoPower with failed_step() and resource_status() when one refused; what
  // was turned on before is turned off again. Busy when attached already.
  [[nodiscard]] Status attach();
  void detach();
  bool attached() const { return attached_; }
  // `core`, `stacks`, `coregroup`. NoPower as attach(); InvalidArgument when not attached. Ok when on already.
  [[nodiscard]] Status clocks_on();
  void clocks_off();
  bool clocks_running() const { return clocks_on_; }

  uint32_t assumed() const { return assumed_; }
  const char* failed_step() const { return failed_step_; }
  driver::ResourceStatus resource_status() const { return resource_status_; }

 private:
  // Ok: held; Unsupported (or no control): assumed (`assumed_bit`); anything else: the failure is recorded and false returned.
  [[nodiscard]] bool take(driver::ResourceStatus status, uint32_t assumed_bit, const char* step, bool* held);
  void domains_off(uint32_t count);
  void supplies_off();
  void clocks_off_from(uint32_t count);

  driver::IResourceControl* control_;
  const driver::PlatformDevice& device_;
  const PlatformDescription& description_;
  bool attached_ = false, clocks_on_ = false;
  uint32_t domains_held_ = 0;                   // bit i: domain i (in the node's order) is held
  bool mali_held_ = false, sram_held_ = false;
  bool clock_held_[3] = {};                     // core, stacks, coregroup
  uint32_t assumed_ = 0;
  const char* failed_step_ = "";
  driver::ResourceStatus resource_status_ = driver::ResourceStatus::Ok;
};

}  // namespace hardware::mali_csf
