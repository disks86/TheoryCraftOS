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

// What the OS learns about an AGX GPU before the firmware runs: the identity and core masks from the `sgx` registers (Agx.md 1.2), the
// firmware structure layout from the devicetree's firmware version (8.1), and the fault registers (5.2, 14.2).
#pragma once
#include <stdint.h>
#include "AgxChip.hpp"
#include "AgxStatus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::agx {

inline constexpr uint32_t kMaxClusters = 64;   // DRM_ASAHI_MAX_CLUSTERS

struct GpuIdentity {
  uint32_t generation = 0;           // 13 or 14 (gpu_generation)
  bool g14x = false;                 // generation code 6: the multi-cluster G14 parts
  char variant = 0;                  // 'P', 'G', 'S', 'C', 'D'
  uint32_t revision_code = 0;        // 0x00 A0 .. 0x21 C1, gpu_revision unchanged
  uint32_t firmware_revision = 0;    // A0 = 1 .. C1 = 6, a G14X B1 given as B0 (3)
  uint32_t dies = 0;
  uint32_t clusters = 0;
  uint32_t cores_per_cluster = 0;
  uint32_t gps_per_cluster = 0;
  uint32_t frags_per_cluster = 0;    // taken equal to the core count
  uint32_t core_masks[kMaxClusters] = {};
  uint32_t id_unk08 = 0, id_unk18 = 0;   // read and kept for the log only
};

// Reads and checks the identity (1.2 steps 1 to 6) against the chip the compatible named. NoDevice for an unknown generation, revision or
// variant code, more than 32 cores per cluster, or masks the registers cannot hold; Io for leftover mask bits or any mismatch with the chip
// table. `out` is complete only on Ok.
[[nodiscard]] Status read_identity(driver::IRegisterSpace& sgx, Soc soc, GpuIdentity* out);

// The firmware revision enumeration of InitData (1.2): A0 = 1 ... C1 = 6, 0 for a code that is not one of the six.
uint32_t firmware_revision_of(uint32_t revision_code, bool g14x);

// --- Firmware versions (8.1).
enum class FirmwareVersion : uint8_t { V12_3, V12_4, V13_0B4, V13_2, V13_3, V13_5 };
enum class GpuLayout : uint8_t { G13, G14, G14X };   // the G of the companion's conditions (G13 < G14 < G14X)

struct FirmwareLayout {
  GpuLayout gpu = GpuLayout::G13;
  FirmwareVersion version = FirmwareVersion::V12_3;
};

// The layout for a chip (T602x is the G14X layout) and the three cells of `apple,firmware-compat` (or `apple,firmware-abi`). Releases m1n1 aliases (12.3.1 to
// 12.3.0, 13.6.1 to 13.5.0) are aliased here as well, for a bootloader that passes the release unchanged; anything else is NoDevice.
[[nodiscard]] Status select_firmware_layout(Soc soc, uint32_t major, uint32_t minor, uint32_t patch, FirmwareLayout* out);

// The differences between layouts that are not structure offsets (8.1).
struct DeviceControlTags {
  uint32_t grow_tvb_ack, recover_channel, idle_power_off, destroy_context, initialize;
};
DeviceControlTags device_control_tags(FirmwareLayout layout);
uint32_t device_control_message_bytes(FirmwareLayout layout);   // the 4-byte tag included
uint32_t statistics_message_bytes(FirmwareLayout layout);       // the 4-byte tag included
uint32_t run_work_queue_message_bytes(FirmwareLayout layout);
uint32_t io_mapping_entries(FirmwareLayout layout);
// The pending-stamp info word (14.2): bit 0 valid, the event slot and the flags.
struct PendingStampInfo {
  uint32_t slot;
  uint32_t flags;
};
PendingStampInfo decode_pending_stamp_info(FirmwareLayout layout, uint32_t info);

// --- Faults (5.2).
enum class FaultReason : uint8_t { Unmapped, AccessFlag, WriteOnlyViolation, ReadOnlyViolation, NoAccess, Unknown };
struct GpuFault {
  bool faulted = false;
  FaultReason reason = FaultReason::Unknown;
  uint32_t reason_code = 0;
  bool read = false;
  uint32_t level = 0;
  uint32_t unit = 0;
  uint32_t vm_slot = 0;
  uint32_t sideband = 0;
  uint64_t address = 0;
  const char* unit_name = "unknown";
  uint32_t unit_instance = 0;   // the high nibble for 0x00..0x9f, bit 4 for 0xe0..0xff
};
GpuFault decode_fault(uint64_t fault_info, uint64_t fault_addr, bool g14x);
// Reads FAULT_INFO (and FAULT_ADDR on G14X) and decodes them.
GpuFault read_fault(driver::IRegisterSpace& sgx, bool g14x);
// The name of a fault unit code ("unknown" outside the table); `instance` gets the unit instance.
const char* fault_unit_name(uint32_t unit, bool g14x, uint32_t* instance);

}  // namespace hardware::agx
