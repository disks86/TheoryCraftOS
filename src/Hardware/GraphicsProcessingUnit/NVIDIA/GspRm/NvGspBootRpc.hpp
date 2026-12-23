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

// The two RPCs queued before GSP boots (docs/Hardware/Nvidia/GspRm.md sections 7.1 step 5 and 7.6): GSP_SET_SYSTEM_INFO with GspSystemInfo
// in the layout of the bound version, and SET_REGISTRY with a PACKED_REGISTRY_TABLE. Both go out with sequence 0 and nobody waits for a
// reply.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpc.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_gsp {

// The results of the ACPI methods RM would call itself (7.6, acpiMethodData). The platform evaluates them; a method that is absent keeps
// status NV_ERR_NOT_SUPPORTED, which is what RM receives.
struct NvGspAcpiData {
  static constexpr uint32_t kMaxEntries = 16;
  struct Dod {
    uint32_t status = kNvErrNotSupported;
    uint32_t count = 0;                    // entries of `ids` used (at most 16)
    uint32_t ids[kMaxEntries] = {};
  } dod;
  struct Jt {
    uint32_t status = kNvErrNotSupported;
    uint32_t caps = 0;
    uint16_t revision = 0;
    bool sbios_caps = false;
  } jt;
  struct MuxEntry {
    uint32_t acpi_id = 0;
    uint32_t mode = 0;
    uint32_t mode_status = kNvErrNotSupported;   // MXDM
    uint32_t part = 0;
    uint32_t part_status = kNvErrNotSupported;   // MXDS
  };
  struct Mux {                              // 535.113.01 only (7.6): left empty for 570.144
    uint32_t count = 0;
    MuxEntry entries[kMaxEntries];
  } mux;
  struct Caps {                             // NVOP _DSM subfunction 0x1a
    uint32_t status = kNvErrNotSupported;
    uint32_t optimus_caps = 0;
  } caps;
};

struct NvGspSystemInfoInput {
  uint64_t bar0 = 0;                // register aperture, physical
  uint64_t bar1 = 0;                // VRAM aperture, physical
  uint64_t instance_bar = 0;        // the instance-memory aperture (PCI BAR3)
  uint16_t pci_domain = 0;
  uint8_t pci_bus = 0;
  uint8_t pci_device = 0;           // slot 0..31
  uint8_t pci_function = 0;         // not carried (7.6), kept for the caller's records
  uint16_t vendor_id = 0, device_id = 0, subsystem_vendor_id = 0, subsystem_id = 0;
  uint8_t revision = 0;
  uint64_t pcie_atomics_op_mask = 0;            // 0 unless atomics are enabled
  uint32_t pcie_atomics_completer_mask = 0;     // 570.144
  uint64_t max_user_va = 0;
  bool primary = false;             // the boot VGA device (570.144)
  NvGspAcpiData acpi;
};

// NVIDIA's nvDomainBusDeviceFunc (7.6): domain in 63:32, bus in 15:8, device (slot) in 7:0.
[[nodiscard]] uint64_t nv_gsp_domain_bus_device(uint16_t domain, uint8_t bus, uint8_t device);

// The input can be encoded: device 0..31, function 0..7, at most 16 entries in each ACPI list.
[[nodiscard]] bool nv_gsp_system_info_valid(const NvGspSystemInfoInput& input);
// Builds GspSystemInfo of `version` into `out` (resized to the structure). False on a bad input (device > 31, more than 16 ACPI entries) or
// no memory.
[[nodiscard]] bool nv_gsp_build_system_info(NvGspVersion version, const NvGspSystemInfoInput& input, ByteBuffer& out);

// A PACKED_REGISTRY_TABLE under construction (7.6).
class NvGspRegistry {
 public:
  static constexpr uint32_t kMaxKeys = 64;
  static constexpr uint32_t kMaxNameBytes = 64;     // without the terminator
  static constexpr uint32_t kMaxValueBytes = 4096;  // a BINARY or STRING value
  static constexpr uint8_t kTypeDword = 1, kTypeBinary = 2, kTypeString = 3;

  explicit NvGspRegistry(allocators::IAllocator& allocator) : names_(allocator), values_(allocator) {}

  // The three keys the Linux drivers send: RMSecBusResetEnable, RMForcePcieConfigSave, RMDevidCheckIgnore, each 1.
  [[nodiscard]] bool add_defaults();
  // Adds or replaces a key. False on a bad name (empty, too long, containing '\0', '=' or ';'), too many keys or no memory.
  [[nodiscard]] bool set_dword(StringView name, uint32_t value);
  [[nodiscard]] bool set_binary(StringView name, ConstByteView value);
  // A STRING value is stored with its terminator (the length counts it).
  [[nodiscard]] bool set_string(StringView name, StringView value);
  // Nouveau's NVreg_RegistryDwords form: "key=value;key=value", values decimal or 0x-prefixed hex, an empty item ignored. All or nothing:
  // false (and no key changed) on any malformed item.
  [[nodiscard]] bool set_user_dwords(StringView text);

  uint32_t count() const { return count_; }
  // The table: size, numEntries, the entries, then the names, then the BINARY/STRING data.
  [[nodiscard]] bool build(ByteBuffer& out) const;

 private:
  struct Key {
    uint32_t name_offset = 0;   // in names_
    uint32_t name_bytes = 0;
    uint8_t type = 0;
    uint32_t dword = 0;
    uint32_t value_offset = 0;  // in values_
    uint32_t value_bytes = 0;
  };
  Key* find(StringView name);
  [[nodiscard]] bool set(StringView name, uint8_t type, uint32_t dword, ConstByteView value, bool terminate);

  ByteBuffer names_;    // every name, each followed by its terminator
  ByteBuffer values_;   // BINARY and STRING data (replaced values stay as garbage until build compacts: build writes only live ones)
  Key keys_[kMaxKeys];
  uint32_t count_ = 0;
};

// Queues GSP_SET_SYSTEM_INFO and SET_REGISTRY with sequence 0, without waiting (7.1 step 5).
[[nodiscard]] NvGspRpcStatus nv_gsp_send_boot_rpcs(NvGspRpc& rpc, const NvGspSystemInfoInput& system, const NvGspRegistry& registry);

}  // namespace hardware::nv_gsp
