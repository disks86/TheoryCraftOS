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

// The display outputs of an R600/R700 board and the modes a monitor offers (docs/Hardware/AMD/R600R700.md 12; RadeonKmsCore.md 12.10,
// 12.11; AtomBios.md 12.2 to 12.4, 12.12, 12.15).
//
// Outputs: the BIOS object table (Object_Header, AtomBios.md 12.2) is read with the board quirks of 12.15 and every display path of one
// connector object is merged into one output: its analog encoder (the DAC) and its digital encoder with the ATOM device each drives, the
// DDC line (GPIO_I2C_Info, with the DCE3 fix-up of 12.15), and the hot-plug pin (GPIO_Pin_LUT against AVIVO_DC_GPIO_HPD_A). AMD marks
// SupportedDevicesInfo obsolete from R600 (AtomBios.md 12.2.1), so an image without an object table is read through it only as a
// fallback. TV and component paths are not outputs (12.2 step 2).
//
// Modes: the detailed timing descriptors of the EDID base block and of its CTA extensions (VESA E-EDID 1.4 section 3.10.2; CTA-861 7.5:
// the DTDs start at the offset in byte 2 of the extension), and for a monitor without an EDID the VESA DMT modes 640x480, 800x600 and
// 1024x768 at 60 Hz. Interlaced, stereo and analog-composite DTDs are not offered (the desktop drives progressive modes only).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kMaxOutputs = 16;
inline constexpr uint32_t kAvivoDcGpioHpdA = 0x7E94;   // RadeonKmsCore.Registers: the HPD GPIO register of AVIVO and DCE3

// The analog encoders (DAC A and B, pre-AVIVO and KLDSCP forms); every other internal encoder drives a digital link.
bool encoder_is_analog(uint8_t encoder_object_id);
// The encoders on the chip itself (ENCODER_OBJECT_ID_INTERNAL_*); anything else is an external encoder or bridge.
bool encoder_is_internal(uint8_t encoder_object_id);

struct AmdR600Output {
  amd_radeon::AtomConnector connector = amd_radeon::AtomConnector::Vga;
  ConnectorType kind = ConnectorType::Unknown;    // what the monitor code shows
  uint8_t connector_object_id = 0;                // CONNECTOR_OBJECT_ID_* (bits 7:0 of the object)
  uint16_t devices = 0;                           // the ATOM_DEVICE_*_SUPPORT bits of every merged path
  uint8_t analog_encoder = 0;                     // ENCODER_OBJECT_ID_*, 0 none
  uint16_t analog_device = 0;
  uint8_t digital_encoder = 0;
  uint16_t digital_device = 0;
  bool link_b = false;                            // the digital encoder drives link B of its PHY
  bool external_encoder = false;                  // a path goes through an external encoder or bridge
  uint8_t ext_encoder = 0;                        // its ENCODER_OBJECT_ID (the first one of the paths), 0 none
  uint8_t ext_encoder_enum = 0;                   // its GRAPH_OBJECT_ENUM_ID (1 to 3)
  bool router = false;                            // a path goes through a DDC/data router
  amd_radeon::DdcRouter ddc_router;               // the router's expander (valid when the BIOS gives its I2C record and line)
  amd_radeon::RadeonI2cLines router_bus;          // the DDC line the expander sits on
  bool has_ddc = false;
  amd_radeon::RadeonI2cLines ddc;                 // the DDC line (registers as byte offsets)
  uint8_t hpd = amd_radeon::kAtomNoHpd;           // the hot-plug pin, 0 to 5
  char name[16] = {};                             // "DVI-1", "HDMI-1", ...

  bool panel() const { return connector == amd_radeon::AtomConnector::Lvds || connector == amd_radeon::AtomConnector::Edp; }
  bool displayport() const {
    return connector == amd_radeon::AtomConnector::DisplayPort || connector == amd_radeon::AtomConnector::Edp;
  }
  // A DP-to-VGA/LVDS bridge (Nutmeg, Travis) sits between the encoder and the connector: the link is DisplayPort whatever the connector.
  bool dp_bridge() const;
  // The encoder drives a DisplayPort link (a DP or eDP connector, or a bridge): the sink is reached over AUX.
  bool dp_link() const { return displayport() || dp_bridge(); }
};

struct AmdR600Outputs {
  uint32_t count = 0;
  uint32_t skipped = 0;          // paths that are not outputs (TV, component, unknown connectors) or were dropped by a quirk
  bool object_table = false;     // read from the Object_Header (false: SupportedDevicesInfo)
  AmdR600Output outputs[kMaxOutputs];
};

enum class AmdR600OutputsStatus : uint8_t {
  Ok,
  NoTable,     // neither table is in the image
  Malformed,   // a table leaves the image or breaks its own limits (AtomError::TableMalformed / BadRevision)
  TooMany,     // more connectors than kMaxOutputs
};
const char* outputs_status_name(AmdR600OutputsStatus status);

// The board's PCI ids for the quirks of AtomBios.md 12.15.
struct AmdR600BoardIds {
  uint16_t device = 0, subsystem_vendor = 0, subsystem_device = 0;
};

// Reads the outputs. `paths` is scratch storage for the object-table walk (about 6 KB: the caller allocates it).
[[nodiscard]] AmdR600OutputsStatus read_outputs(const amd_atom::AmdAtomImage& image, const AmdR600Chip& chip, const AmdR600BoardIds& ids,
                                                amd_atom::AtomDisplayPaths& paths, AmdR600Outputs* out);

// One display mode as the CRTC takes it: progressive, totals and sync positions in pixels and lines.
struct AmdR600Mode {
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool nhsync = false, nvsync = false, csync = false;
  bool preferred = false;

  // The refresh rate in mHz (0 for an empty mode).
  uint32_t refresh_millihz() const;
  // Sizes and positions in order (display < sync start < sync end <= total), a clock: what the CRTC tables can take.
  bool sane() const;
  amd_radeon::AtomCrtcTiming timing() const;
  bool operator==(const AmdR600Mode&) const = default;
};

// One 18-byte detailed timing descriptor. False for a display descriptor (clock 0), an interlaced, stereo or analog-composite timing,
// or one whose values are not sane.
[[nodiscard]] bool edid_dtd_mode(ConstByteView dtd, AmdR600Mode* out);
// The DTDs of an EDID (base block and CTA extensions with a correct checksum) into `out`, the first of the base block marked preferred;
// returns how many were stored. A base block that is not an EDID (header, checksum) gives none. Duplicates are left out.
uint32_t edid_modes(ConstByteView edid, ArrayView<AmdR600Mode> out);
// What the mode set needs from an EDID: a valid base block (header, checksum, not all of its descriptor bytes zero), the input type
// (byte 20 bit 7: digital), whether a CTA extension carries the HDMI vendor-specific data block (IEEE OUI 00-0C-03, CTA-861 7.5.4) and
// whether one sets basic audio.
struct AmdR600EdidSink {
  bool digital = false;
  bool hdmi = false;
  bool audio = false;   // a CTA extension (revision 2 or later) sets "basic audio" (byte 3 bit 6)
};
[[nodiscard]] bool edid_sink(ConstByteView edid, AmdR600EdidSink* out);

// VESA DMT 640x480, 800x600 and 1024x768 at 60 Hz, for a monitor that gives no EDID.
ArrayView<const AmdR600Mode> fallback_modes();

}  // namespace hardware::amd_r600
