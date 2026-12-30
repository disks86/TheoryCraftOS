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

// The display outputs of an Evergreen, Northern Islands or Trinity board (docs/Hardware/AMD/EvergreenNorthernIslands.md 12, 18 step 15;
// AtomBios.md 12.2 to 12.4 and 12.15): the BIOS object table (Object_Header, crev 2 or later) with the connector quirks of 12.15, every
// display path of one connector object merged into one output (its analog encoder, the DAC, and its digital encoder with the ATOM device
// each drives), the DDC line of the connector (GPIO_I2C_Info with the DCE4 fix-up of 12.15), and its hot-plug pin (GPIO_Pin_LUT against
// DC_GPIO_HPD_A, 0x64B4). SupportedDevicesInfo is obsolete on these chips (AtomBios.md 12.2.1: AMD marks it so from R600 on) and every
// DCE4 image carries the object table: an image without one has no outputs. TV and component paths are not outputs (12.2 step 2).
//
// A path through a DDC/data router (Apple boards: an I2C GPIO expander that switches a shared DDC or clock/data pair, RadeonKmsCore
// 12.11) keeps the router of the connector's position: its I2C line and address and the mux pins and states of its DDC and clock/data
// path records. A path through an external encoder (the DP bridges Nutmeg and Travis, or another external encoder) keeps that encoder's
// object id and instance (ExternalEncoderControl selects ENCODER1 to ENCODER3 by the instance, AtomBios.md 12.10). Outputs that this
// layer does not drive are kept in the list, marked, so the monitor code can show the connector: a router without an I2C record or whose
// line is not in GPIO_I2C_Info, and an external encoder whose instance is not 1 to 3 or which has no encoder on the chip in front of it;
// the mode set refuses them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"

namespace hardware::amd_evergreen {

inline constexpr uint32_t kMaxOutputs = 16;
// DC_GPIO_HPD_A as a dword index: the register GPIO_Pin_LUT names for the hot-plug pins (AtomBios.md 12.4).
inline constexpr uint32_t kHpdGpioRegisterIndex = 0x64B4 / 4;

// The analog encoders (the DACs) and the encoders on the chip (everything else is an external encoder or bridge).
bool encoder_is_analog(uint8_t encoder_object_id);
bool encoder_is_internal(uint8_t encoder_object_id);

enum class OutputBridge : uint8_t { None, Nutmeg, Travis, Other };

struct AmdEvergreenOutput {
  amd_radeon::AtomConnector connector = amd_radeon::AtomConnector::Vga;
  ConnectorType kind = ConnectorType::Unknown;   // what the monitor code shows
  uint16_t connector_object = 0;                 // the whole connector object id (type, enum, id)
  uint8_t connector_object_id = 0;               // CONNECTOR_OBJECT_ID_* (bits 7:0 of the object)
  uint16_t devices = 0;                          // the ATOM_DEVICE_*_SUPPORT bits of every merged path
  uint8_t analog_encoder = 0;                    // ENCODER_OBJECT_ID_*, 0 none
  uint16_t analog_device = 0;
  uint8_t digital_encoder = 0;
  uint16_t digital_device = 0;
  bool link_b = false;                           // the digital encoder drives link B of its PHY
  bool hbr2 = false;                             // the digital encoder's capability record says HBR2 capable and enabled
  OutputBridge bridge = OutputBridge::None;      // an external encoder on the path
  uint8_t bridge_encoder = 0;                    // its ENCODER_OBJECT_ID
  uint8_t bridge_enum = 0;                       // its GRAPH_OBJECT_ENUM_ID (the instance, 1-based)
  bool router = false;                           // a path goes through a DDC/data router
  amd_radeon::DdcRouter ddc_router;              // that router (valid: it has an I2C record for this connector)
  amd_radeon::RadeonI2cLines router_lines;       // the router's own I2C line
  bool has_ddc = false;
  bool shared_ddc = false;                       // another output uses the same DDC line
  uint8_t ddc_id = 0;                            // the line's sucI2cId (the AUX engine of a DP connector is its low nibble)
  amd_radeon::RadeonI2cLines ddc;                // the line's GPIO registers (byte offsets) and bits
  uint8_t hpd = amd_radeon::kAtomNoHpd;          // the hot-plug pin, 0 to 5
  char name[16] = {};                            // "DVI-1", "HDMI-1", ...

  bool panel() const { return connector == amd_radeon::AtomConnector::Lvds || connector == amd_radeon::AtomConnector::Edp; }
  bool displayport() const {
    return connector == amd_radeon::AtomConnector::DisplayPort || connector == amd_radeon::AtomConnector::Edp;
  }
  // A DisplayPort bridge (Nutmeg DP-to-VGA, Travis DP-to-LVDS) is in front of the connector: the digital encoder sends DisplayPort to it.
  bool dp_bridge() const { return bridge == OutputBridge::Nutmeg || bridge == OutputBridge::Travis; }
  // An external encoder ExternalEncoderControl can address: instance 1 to 3, driven by an encoder on the chip.
  bool bridge_usable() const { return bridge_enum >= 1 && bridge_enum <= 3 && digital_encoder != 0; }
  // A router this layer can switch: its I2C record and line are known.
  bool router_usable() const { return ddc_router.valid && router_lines.valid; }
  // What the mode set drives: internal encoders, an external encoder it can address, and no router or one it can switch.
  bool drivable() const {
    return (!router || router_usable()) && (bridge == OutputBridge::None || bridge_usable()) &&
           (analog_encoder != 0 || digital_encoder != 0);
  }
};

struct AmdEvergreenOutputs {
  uint32_t count = 0;
  uint32_t skipped = 0;   // paths that are not outputs (TV, component, unknown connectors) or were dropped by a quirk
  AmdEvergreenOutput outputs[kMaxOutputs];
};

enum class OutputsStatus : uint8_t {
  Ok,
  NoTable,     // the image has no object table
  Malformed,   // a table leaves the image or breaks its own limits
  TooMany,     // more connectors than kMaxOutputs
};
const char* outputs_status_name(OutputsStatus status);

// The board's PCI ids for the quirks of AtomBios.md 12.15.
struct BoardIds {
  uint16_t device = 0, subsystem_vendor = 0, subsystem_device = 0;
};

// A path's router as RadeonKmsCore's router code takes it: the 7-bit address, the DDC and clock/data mux pins (ucMuxControlPin, a pin
// mask) and the connector's states. Not valid for a router the object table does not have, one the connector is not a destination of,
// or one without an I2C record.
amd_radeon::DdcRouter ddc_router_of(const amd_atom::AtomPathRouter& router);
// The GPIO registers of a GPIO_I2C_Info entry as RadeonKmsCore's I2C code takes them (byte offsets, one bit each).
amd_radeon::RadeonI2cLines i2c_lines_of(const amd_atom::AtomI2cLine& line);

// Reads the outputs. `paths` is scratch storage for the object-table walk (about 6 KB: the caller allocates it).
[[nodiscard]] OutputsStatus read_outputs(const amd_atom::AmdAtomImage& image, const AmdEvergreenChip& chip, const BoardIds& ids,
                                         amd_atom::AtomDisplayPaths& paths, AmdEvergreenOutputs* out);

}  // namespace hardware::amd_evergreen
