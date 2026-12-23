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

// The connectors of boards described by SupportedDevicesInfo (docs/Hardware/AMD/AtomBios.md 12.2.1, radeon's walk, steps 1-9) and the board
// quirks radeon applies to both connector paths (12.15). The GPIO_I2C_Info fix-ups of 12.15 are AtomI2cFixup (AmdAtomDisplayObjects.hpp).
//
// 12.2 advises a native driver to prefer the object table (read_display_paths, Object_Header crev 2+) and to fall back to SupportedDevicesInfo;
// the order is the chip unit's choice, both readers are here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

// The PCI ids the quirks of 12.15 match on.
struct AtomBoardId {
  uint16_t device = 0;
  uint16_t subsystem_vendor = 0;
  uint16_t subsystem_device = 0;
};

// What 12.2.1 step 7 and step 9 need to know of the chip.
struct AtomLegacyChip {
  AtomBoardId board;
  bool avivo = false;          // R5xx (RV515) and later: the KLDSCP / LVTM encoders
  bool rs300_class = false;    // RS300, RS400, RS480
  bool rs600_class = false;    // RS600, RS690, RS740
  bool igp = false;            // an integrated GPU (step 9's dual-link rule is for discrete boards)
  AtomI2cFixup i2c_fixup = AtomI2cFixup::None;
};

// Pseudo line ids of devices that have no DDC (12.2.1 steps 3 and 8).
inline constexpr uint16_t kLineTv1 = 50;
inline constexpr uint16_t kLineTv2 = 51;
inline constexpr uint16_t kLineCv = 52;
inline constexpr uint16_t kLineLcdShared = 53;

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.15 connector quirks

// One device (SupportedDevicesInfo) or display path (object table) as the quirks see it.
struct AtomQuirkTarget {
  uint16_t devices = 0;       // the ATOM_DEVICE_*_SUPPORT bit of the device or path
  AtomConnectorType type = AtomConnectorType::Unknown;
  // radeon's line_mux slot: the line id on the SupportedDevicesInfo path, the connector object id on the object-table path. Some quirks
  // write it (line ids 53, 0x90, 0, and the connector object ids 0x310F and 0x3103).
  uint16_t line_mux = 0;
  bool has_ddc = false;       // a DDC line is assigned
  uint8_t ddc_line = 0;       // its line id (sucI2cId)
};

// Applies the connector quirks of 12.15 for `board`. False: the quirk drops the device (or path).
[[nodiscard]] bool apply_connector_quirks(const AtomBoardId& board, AtomQuirkTarget* target);

// Applies them to every path of an Object_Header walk: a dropped path is removed (and counted in `skipped`), the others take the new connector
// type, DDC line and, through radeon's line_mux slot, connector object id.
void apply_connector_quirks(const AtomBoardId& board, AtomDisplayPaths* paths);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.2.1 SupportedDevicesInfo

inline constexpr uint32_t kMaxBoardDevices = 16;

struct AtomBoardConnector {
  AtomConnectorType type = AtomConnectorType::Unknown;
  uint16_t devices = 0;              // ATOM_DEVICE_*_SUPPORT bits of every device merged into the connector
  uint16_t line_mux = 0;             // the line id the devices share (or a pseudo id: kLineTv1, ...)
  bool has_ddc = false;              // a valid GPIO_I2C_Info line serves the connector
  uint8_t ddc_line = 0;              // its id (look it up with find_i2c_line and the chip's fix-up)
  uint8_t hpd_pin = 0;               // 1-6 = HPD1-HPD6, 0 = none
  uint16_t connector_object = 0;     // step 9: connector object id (type 3, enum 1)
  uint8_t encoder_count = 0;
  uint16_t encoders[kMaxBoardDevices] = {};   // step 7: one encoder object id (type 2, enum 1) per device that has one
};

struct AtomBoardConnectors {
  uint8_t frev = 0, crev = 0;
  uint16_t device_support = 0;
  uint8_t entries = 0;               // device indices walked: min(10 or 16, what the table's size holds)
  uint8_t count = 0;
  uint8_t dropped_by_quirk = 0;
  uint8_t digital_tv2 = 0;           // bit-6 entries whose connector type is digital: logged by a native driver (12.2.1, section 19)
  bool xtmds_present = false, xtmds_dual_link = false;
  AtomBoardConnector connectors[kMaxBoardDevices];
};

// Runs radeon's walk (12.2.1 steps 1-9) with the quirks of 12.15. TableMissing without the table; BadRevision for frev 0 or above 2;
// TableMalformed when the table is shorter than its usDeviceSupport field.
[[nodiscard]] AtomError read_supported_devices(const AmdAtomImage& image, const AtomLegacyChip& chip, AtomBoardConnectors* out);

// Step 7 (radeon_get_encoder_enum): the encoder object id (type 2, enum 1) of device index `device` with DAC nibble `dac`, or 0 for none.
uint16_t legacy_device_encoder(uint8_t device, uint8_t dac, const AtomLegacyChip& chip);

// Step 2: the connector type of a SupportedDevicesInfo connector-type nibble (Unknown for 0, 8, 9, 12, 13).
AtomConnectorType supported_devices_connector_type(uint8_t nibble);

}  // namespace hardware::amd_atom
