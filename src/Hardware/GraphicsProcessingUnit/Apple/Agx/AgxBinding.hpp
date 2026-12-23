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

// The device-tree binding of the AGX GPU node (Agx.md 4.1, 4.2, 7.2 steps 1 and 3): the `asc` and `sgx` windows, the mailbox node that
// `mboxes` names with its four interrupts (by name, or in the binding's order when unnamed), the six reserved memory regions by name, the
// firmware version cells (`apple,firmware-compat`, else `apple,firmware-abi`) and the layout they select, the `ps_gfx` power domain, and
// the DMA mask from the chip's UAT output size.
//
// The reserved-memory nodes have no `compatible` in the reference trees, so the platform bus does not list them; a region is found through
// an IAgxRegionResolver: the devicetree itself (AgxFdtRegionResolver, when the caller has the tree) or the bus (AgxBusRegionResolver, for
// a bus that lists the nodes). See the status file's integration request for the shared layer.
#pragma once
#include <stdint.h>
#include "AgxChip.hpp"
#include "AgxIdentity.hpp"
#include "AgxStatus.hpp"
#include "Hardware/Driver/Fdt.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::agx {

enum class AgxRegion : uint8_t { Ttbs, PageTables, Handoff, HwCalA, HwCalB, Globals, Count };
inline constexpr uint32_t kRegionCount = static_cast<uint32_t>(AgxRegion::Count);
inline constexpr const char* kRegionNames[kRegionCount] = {"ttbs", "pagetables", "handoff", "hw-cal-a", "hw-cal-b", "globals"};

// The mailbox interrupts, in the binding's order (4.2).
enum class AgxMailboxInterrupt : uint8_t { SendEmpty, SendNotEmpty, RecvEmpty, RecvNotEmpty, Count };
inline constexpr uint32_t kMailboxInterruptCount = static_cast<uint32_t>(AgxMailboxInterrupt::Count);
inline constexpr const char* kMailboxInterruptNames[kMailboxInterruptCount] = {"send-empty", "send-not-empty", "recv-empty", "recv-not-empty"};

inline constexpr uint64_t kAscMinBytes = 0x4000;       // the ASC control block the reference driver maps (CPU_CONTROL at 0x44)
inline constexpr uint64_t kSgxMinBytes = 0xe0150c;     // up to the last register the OS reads (CORE_MASKS_G14X + 8)
inline constexpr uint64_t kMailboxMinBytes = 0x840;    // up to I2A_RECV1 + 8

struct AgxMemoryRegion {
  uint64_t base = 0;
  uint64_t bytes = 0;
  uint64_t used_bytes = 0;   // m1n1's `debug,<name>-size` on the GPU node (the exact size of the blob it wrote), 0 when absent
};

// Finds a reserved-memory node by phandle. NotFound when there is no such node or it has no address; NoDevice when it is disabled (the
// bootloader did not prepare it).
class IAgxRegionResolver {
 public:
  [[nodiscard]] virtual Status resolve(uint32_t phandle, StringView name, AgxMemoryRegion* out) const = 0;

 protected:
  constexpr IAgxRegionResolver() = default;
  ~IAgxRegionResolver() = default;
};

class AgxFdtRegionResolver final : public IAgxRegionResolver {
 public:
  explicit AgxFdtRegionResolver(const driver::FdtReader& tree) : tree_(tree) {}
  [[nodiscard]] Status resolve(uint32_t phandle, StringView name, AgxMemoryRegion* out) const override;

 private:
  const driver::FdtReader& tree_;
};

class AgxBusRegionResolver final : public IAgxRegionResolver {
 public:
  explicit AgxBusRegionResolver(const driver::IPlatformBus& bus) : bus_(bus) {}
  [[nodiscard]] Status resolve(uint32_t phandle, StringView name, AgxMemoryRegion* out) const override;

 private:
  const driver::IPlatformBus& bus_;
};

struct AgxBinding {
  Soc soc = Soc::T8103;
  FirmwareLayout layout;
  uint32_t firmware_compat[3] = {};
  driver::PlatformRange asc, sgx, mailbox;
  const driver::PlatformDevice* mailbox_device = nullptr;
  driver::PlatformInterrupt interrupts[kMailboxInterruptCount];
  bool has_interrupt[kMailboxInterruptCount] = {};
  AgxMemoryRegion regions[kRegionCount];
  bool has_power_domain = false;
  uint64_t dma_mask = 0;   // 2^uat_oas - 1 (7.2 step 1)

  const AgxMemoryRegion& region(AgxRegion which) const { return regions[static_cast<uint32_t>(which)]; }
  const driver::PlatformInterrupt* interrupt(AgxMailboxInterrupt which) const {
    const uint32_t i = static_cast<uint32_t>(which);
    return has_interrupt[i] ? &interrupts[i] : nullptr;
  }
};

// Reads the binding of `device`. NoDevice for a compatible that names no AGX chip, a firmware release no layout accepts (8.1), or a
// region the bootloader did not enable; Invalid for a missing or malformed required item; NotFound for a region the resolver cannot find.
// `failure` receives a short static text naming the item (for the instance's status()).
[[nodiscard]] Status agx_read_binding(const driver::PlatformDevice& device, const driver::IPlatformBus& bus, const IAgxRegionResolver& regions,
                                      AgxBinding* out, const char** failure);

// The `ps_gfx` power domain (7.2 step 1). Without a resource control, or when it answers Unsupported, the domain is taken to be on as the
// bootloader left it (it started the coprocessor) and nothing is switched off later.
class AgxPowerDomain {
 public:
  [[nodiscard]] Status on(driver::IResourceControl* resources, const driver::PlatformDevice& device, bool has_domain);
  void off();
  bool switched() const { return resources_ != nullptr; }

 private:
  driver::IResourceControl* resources_ = nullptr;
  const driver::PlatformDevice* device_ = nullptr;
};

}  // namespace hardware::agx
