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

// MXM modules (docs/Hardware/Nvidia/VideoBios.md section 6, "MXM"): the SOR and DDC maps of BIT 'x' with the built-in maps, the MXM
// System Information Structure (SIS) from its three sources (through NvVbiosMxmPlatform, since the I2C bus, ACPI and WMI are not the
// unit's), its parse, and the sanitising of a DCB 4.0/4.1 output list against it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

// The SOR map entry for MXM digital connection `connection`: bits 3:0 = SOR (as an OR mask), bits 5:4 = link mask. From the 'x' table
// (versions 0x10, 0x11; 0 beyond its count); without one, the built-in map of `chip` (the VBIOS version's chip byte: G84/G86, G92,
// G94/G96, G98; 0 beyond the map). Absent when neither exists (a chip without a built-in map), UnknownVersion for another table version.
[[nodiscard]] NvVbiosTableStatus mxm_sor_map(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, uint8_t chip, uint8_t connection,
                                             uint8_t* out);
// The DDC map entry for MXM DDC port `port`: bits 3:0 = I2C index for non-DP outputs, bits 7:4 = for DP. From the 'x' table (version 0x10,
// 0 beyond its count); without one, the MXM 2.x default (port << 4) | port.
[[nodiscard]] NvVbiosTableStatus mxm_ddc_map(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, uint8_t port, uint8_t* out);

// --- SIS ---------------------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kMxmSisSignature = 0x5f4d584d;   // "MXM_"
inline constexpr uint32_t kMxmSisHeaderBytes = 8;

struct NvVbiosMxmOutputDevice {
  uint32_t at = 0;            // offset of the descriptor in the SIS
  uint8_t type = 0;           // output type (DCB type codes)
  uint8_t ddc_port = 0;
  uint8_t connector_type = 0; // MXM connector type (0x01 LVDS, 0x02 HDMI, 0x03 DVI-D, 0x07 internal DP, 0x0e eDP, ...)
  uint8_t digital_connection = 0;
};

enum class NvVbiosSisStatus : uint8_t {
  Ok,
  Truncated,        // the view ends before the header, the structure or a descriptor
  BadSignature,
  BadVersion,       // not 2.0, 2.1 or 3.0
  BadChecksum,
  UnknownDescriptor // a descriptor type whose size the document does not give (8 - 15): the walk cannot go on
};

class NvVbiosMxmSis {
 public:
  static constexpr uint32_t kMaxOutputDevices = 16;
  // Checks the header, the checksum over header + length and walks every descriptor.
  [[nodiscard]] NvVbiosSisStatus parse(ConstByteView sis);
  uint16_t version() const { return version_; }   // 0x0200, 0x0201, 0x0300
  uint32_t output_device_count() const { return output_count_; }
  bool output_devices_overflowed() const { return overflowed_; }
  const NvVbiosMxmOutputDevice* output_device(uint32_t index) const { return index < output_count_ ? &outputs_[index] : nullptr; }
  uint32_t descriptor_count() const { return descriptor_count_; }

 private:
  uint16_t version_ = 0;
  NvVbiosMxmOutputDevice outputs_[kMaxOutputDevices];
  uint32_t output_count_ = 0, descriptor_count_ = 0;
  bool overflowed_ = false;
};

// The platform services the SIS comes from. Implemented by the family unit over its I2C engine and the ACPI/WMI layers.
class NvVbiosMxmPlatform {
 public:
  // Reads out.size() bytes from `offset` of the I2C device at 7-bit `address7` on DCB I2C index `bus`.
  [[nodiscard]] virtual bool eeprom_read(uint8_t bus, uint8_t address7, uint8_t offset, ByteView out) = 0;
  // ACPI _DSM, GUID 4004A400-917D-4CF2-B89C-79B62FD55665, `revision`, function 0x10, argument buffer {0}: the returned buffer into
  // `out`, its size in *length.
  [[nodiscard]] virtual bool acpi_dsm_mxms(uint32_t revision, ByteView out, uint32_t* length) = 0;
  // WMI GUID F6CB5C3C-9CAE-4EBD-B577-931EA32A2CC0 with {"MXMI", version, 0} (*out_version) and {"MXMS", version, 0} (the structure).
  [[nodiscard]] virtual bool wmi_mxmi(uint8_t version, uint8_t* out_version) = 0;
  [[nodiscard]] virtual bool wmi_mxms(uint8_t version, ByteView out, uint32_t* length) = 0;

 protected:
  ~NvVbiosMxmPlatform() = default;
};

enum class NvVbiosSisSource : uint8_t { None, Eeprom, AcpiDsm, Wmi };
// The _DSM revision of an MXM BCD version: (version & 0xf0) << 4 | (version & 0x0f).
uint32_t mxm_dsm_revision(uint8_t version);
// Tries the EEPROM (7-bit 0x54, then 0x56, on the bus of DDC map entry 1's low nibble; 0xf = none), ACPI _DSM, then WMI, and keeps the
// first that parses. `buffer` holds the structure; *sis is the part of it that was used. None when no source gives a valid SIS.
[[nodiscard]] NvVbiosSisSource fetch_mxm_sis(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, NvVbiosMxmPlatform& platform, ByteView buffer,
                                             NvVbiosMxmSis* parsed, ConstByteView* sis);

// --- Sanitising --------------------------------------------------------------------------------------------------------------------------

struct NvVbiosMxmConnectorOverride {
  bool set = false;
  uint8_t type = 0;   // connector table type to use for this DCB connector index
};
struct NvVbiosMxmSanitiseResult {
  uint32_t disabled = 0, matched = 0;
  NvVbiosMxmConnectorOverride connectors[16];   // by DCB connector index (applied only for an SIS of version 3.0)
  uint32_t unmatched_devices = 0;               // SIS output devices no DCB output used
};
// For each output of a DCB 4.0/4.1 list: find an unused SIS output device of the same type (digital ones also matching the SOR map's OR
// and link), disable the output when there is none, else take its I2C index from the DDC map, its link from the SOR map and correct the
// power-script bit and the connector type. UnknownVersion when the DCB is not 4.0/4.1.
[[nodiscard]] NvVbiosTableStatus sanitise_dcb_with_mxm(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, uint8_t chip, const NvVbiosMxmSis& sis,
                                                       NvVbiosDcb* dcb, NvVbiosMxmSanitiseResult* out);

}  // namespace nv_vbios
}  // namespace hardware
