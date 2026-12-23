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

// The display configuration block of the NVIDIA video BIOS (docs/Hardware/Nvidia/VideoBios.md section 6, "DCB: display configuration
// block", its output entries and connector table, and the DCB rows of section 16): the header of every version from 1.5 to 4.1, the
// output list with every field of both words decoded by type, the merge below DCB 2.1, the IED/DP match keys, the board quirks keyed by
// PCI IDs, the connector table and the made-up connectors of the pre-NV50 path.
//
// The DCB is read from the image and never written: where the reference patches the ROM copy (quirks, MXM sanitising), the unit changes
// its own decoded list instead.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

// PCI identity of the board, for the quirks of section 16 (the unit never reads PCI configuration space itself).
struct NvVbiosPciIds {
  uint16_t vendor = 0, device = 0, subsystem_vendor = 0, subsystem_device = 0;
  bool is(uint16_t dev, uint16_t sub_vendor, uint16_t sub_device) const {
    return vendor == 0x10de && device == dev && subsystem_vendor == sub_vendor && subsystem_device == sub_device;
  }
};

// --- Header ------------------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kDcbSignature = 0x4edcbdcb;
inline constexpr uint16_t kDcbPointer = 0x36;   // u16 at ROM 0x36

struct NvVbiosDcbHeader {
  uint32_t address = 0;         // ROM address of the DCB
  uint8_t version = 0;
  uint8_t header_length = 0;    // 0x30+: byte +1; 0x20 - 0x2f: 8; 0x15 - 0x1f: 4
  uint8_t entry_count = 0;      // 0x30+: byte +2; below: from the I2C table pointer
  uint8_t entry_length = 0;     // 0x30+: byte +3; 0x20 - 0x2f: 8; 0x15 - 0x1f: 10
  // Table pointers (ROM addresses; 0 = absent, also when the header is too short for the field).
  uint16_t i2c_table = 0;              // +4 (3.0+), +2 below
  uint16_t gpio_table = 0;             // +0x0a (3.0+, header >= 0x0c); DCB 2.2 - 2.x: u16 at DCB - 0x0f when byte DCB - 1 >= 0x13
  uint16_t input_devices_table = 0;    // +0x0c
  uint16_t personal_cinema_table = 0;  // +0x0e
  uint16_t spread_spectrum_table = 0;  // +0x10
  uint16_t extdev_table = 0;           // +0x12
  uint16_t connector_table = 0;        // +0x14 (header >= 0x16)
  bool has_flags = false;              // +0x16
  uint8_t flags = 0;
  uint16_t hdtv_table = 0;             // +0x17 (header >= 25)
  uint16_t switched_outputs_table = 0; // +0x19 (header >= 27)
  // DCB 2.2 - 2.x fixed TV-DAC 0 GPIO (function 0x0c): configuration byte at DCB - 5, line at DCB - 4 bits 7:4.
  bool tv_dac_gpio_present = false, tv_dac_gpio_active_low = false;
  uint8_t tv_dac_gpio_line = 0;

  bool two_boot_displays() const { return has_flags && (flags & 0x01) != 0; }
  uint8_t vip_pin_set() const { return (flags >> 4) & 3; }   // 1 = A, 2 = B
  bool distributed_rendering_a() const { return (flags & 0x40) != 0; }
  bool distributed_rendering_b() const { return (flags & 0x80) != 0; }
  uint32_t first_entry() const { return address + header_length; }
};

// Where the DCB pointer is valid: not on NV04 (chipset 0x04), not on a BMP-only image below BMP 5. `bmp` may be nullptr when the image has
// a BIT. Absent (no pointer, a 0 pointer or a version byte of 0, which asks for a built-in table), UnknownVersion (0x42 and later, or below
// 0x15: not usable), Invalid (signature or DEV_REC missing, I2C pointer in front of the DCB), Truncated.
[[nodiscard]] NvVbiosTableStatus parse_dcb_header(const NvVbiosRom& rom, uint16_t chipset, bool has_bit, const NvVbiosBmp* bmp,
                                                  NvVbiosDcbHeader* out);

// --- Output entries ----------------------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kDcbOutputAnalog = 0, kDcbOutputTv = 1, kDcbOutputTmds = 2, kDcbOutputLvds = 3, kDcbOutputSdi = 5,
                         kDcbOutputDp = 6, kDcbOutputWireless = 8, kDcbOutputEol = 0x0e, kDcbOutputUnused = 0x0f;
inline constexpr uint8_t kDcbI2cNone = 0x0f;

struct NvVbiosDcbOutput {
  uint8_t index = 0;            // position in the DCB (after a merge: of the first entry)
  uint32_t conn = 0, conf = 0;  // the two words as read (after a quirk replaced them)
  // Word 0.
  uint8_t type = 0, i2c_index = 0, heads = 0, connector = 0, bus = 0, location = 0, or_mask = 0;
  bool not_boot_display = false, bbdr = false, virtual_device = false;
  // Word 1, by type (fields of another type stay 0/false).
  uint8_t link = 0;               // SOR link mask (1 = A, 2 = B, 3 = both): TMDS/LVDS/DP on DCB 4.x, LVDS on DCB 2.2+
  bool dual_link = false;
  uint8_t extdev = 0;             // external encoder type, TMDS/LVDS/DP on DCB 4.x with location != 0
  bool i2c_upper_default = false; // conf bit 20
  uint32_t crt_max_khz = 0;       // CRT maximum pixel clock (0 = not given)
  bool tv_component = false;      // TV, DCB 3.0+
  uint8_t tv_sdtv_format = 0, tv_dac = 0, tv_encoder = 0, tv_connectors = 0, tv_hdtv_format = 0;
  bool tv_e = false;
  bool lvds_use_straps = false, lvds_edid_acpi = false, lvds_power_scripts = false;   // DCB 1.5: straps unless conn 13:8 = 0x10
  uint8_t tmds_slave = 0;         // TMDS, DCB 2.2 - 3.x: slave address of an external transmitter
  uint8_t dp_link_bw = 0, dp_lanes = 0;   // DP, DCB 4.x: bw code (0x06/0x0a/0x14/0x1e) and lane count
  bool dfp = false;               // TMDS/LVDS/DP on DCB 4.x: the DFP fields below are valid
  uint8_t dfp_edid_source = 0, dfp_power_control = 0;
  bool dfp_hdmi_allowed = false;
  bool pad_macros = false;        // DCB 4.1 DFP: or_mask is a pad-macro mask and link the pad links

  bool is_digital() const { return type == kDcbOutputTmds || type == kDcbOutputLvds || type == kDcbOutputDp; }
  // The keys of the IED and DP tables (section 6): hasht = extdev << 8 | location << 4 | type (extdev only when location != 0);
  // hashm = heads << 8 | link << 6 | or_mask, where link is 0 below DCB 4.0.
  uint16_t hasht() const;
  uint16_t hashm(uint8_t dcb_version) const;
};
// The mode-set form of hashm for one head: 0x100 << head | ffs(link) << 6 | or_mask.
uint16_t dcb_hashm_for_head(const NvVbiosDcbOutput& output, uint8_t head);

// Decodes one DCB 2.0+ entry (two words) or DCB 1.5 entry (conn, conf at +6). False for a DCB 1.5 type that ends the list.
[[nodiscard]] bool decode_dcb_output(uint8_t version, uint32_t conn, uint32_t conf, uint8_t index, NvVbiosDcbOutput* out);

class NvVbiosDcb {
 public:
  static constexpr uint32_t kMaxOutputs = 32;

  // Header, then every output: stops at an entry whose first word is 0 or 0xffffffff, or of type 0xe; skips type 0xf; applies the
  // board quirks for `ids`, the on-chip TV I2C rule and, below DCB 2.1, the merge.
  [[nodiscard]] NvVbiosTableStatus open(const NvVbiosRom& rom, uint16_t chipset, bool has_bit, const NvVbiosBmp* bmp,
                                        const NvVbiosPciIds& ids);

  const NvVbiosDcbHeader& header() const { return header_; }
  uint32_t output_count() const { return count_; }
  bool outputs_overflowed() const { return overflowed_; }   // more than kMaxOutputs outputs: the rest are dropped
  const NvVbiosDcbOutput* output(uint32_t index) const { return index < count_ ? &outputs_[index] : nullptr; }
  NvVbiosDcbOutput* mutable_output(uint32_t index) { return index < count_ ? &outputs_[index] : nullptr; }

  // The pre-NV50 connector rule (section 6, "Making up connectors"): true when the connector fields were assigned here; the connector
  // table is then to be treated as absent when more than one output was walked (see connector_table_trusted()).
  bool make_up_connectors(const NvVbiosPciIds& ids);
  bool connector_table_trusted() const { return connector_table_trusted_; }

  // Replaces an output's two words and decodes them again (the MXM sanitising rewrites I2C index, link and power-script bits). False when
  // the index is out of range or the new words do not decode.
  [[nodiscard]] bool set_output_words(uint32_t index, uint32_t conn, uint32_t conf);
  // Disables an output (type 0xf) as the MXM sanitising does; it stays in the list so that indexes keep their meaning.
  void disable_output(uint32_t index);

 private:
  [[nodiscard]] bool add(uint32_t conn, uint32_t conf, uint8_t index);
  void merge_below_21();

  NvVbiosDcbHeader header_;
  NvVbiosDcbOutput outputs_[kMaxOutputs];
  uint32_t count_ = 0;
  bool overflowed_ = false;
  bool connector_table_trusted_ = true;
};

// --- Connector table ---------------------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kConnectorVga = 0x00, kConnectorDviA = 0x01, kConnectorTvComposite = 0x10, kConnectorTvSvideo = 0x11,
                         kConnectorTvComponent = 0x13, kConnectorDviI = 0x30, kConnectorDviD = 0x31, kConnectorLvds = 0x40,
                         kConnectorLvdsSpwg = 0x41, kConnectorTmdsInternal = 0x45, kConnectorDp = 0x46, kConnectorEdp = 0x47,
                         kConnectorMiniDp = 0x48, kConnectorStereoDin = 0x60, kConnectorHdmiA = 0x61, kConnectorSpdif = 0x62,
                         kConnectorHdmiC = 0x63, kConnectorWireless = 0x70, kConnectorUsbC = 0x71, kConnectorSkip = 0xff;

struct NvVbiosConnectorTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
  bool has_platform = false;
  uint8_t platform = 0;   // +4 (header of 5 bytes)
};
struct NvVbiosConnector {
  uint8_t index = 0;
  uint32_t raw = 0;
  uint8_t type = 0, location = 0;
  uint8_t hotplug = 0;          // bits 0 - 6 = hot-plug A - G
  uint8_t dp2dvi = 0;           // bits 0 - 3 = dongle detect A - D (GPIO functions 0x4a, 0x4b, 0x53, 0x54)
  uint8_t aux_select = 0;       // bits 0 - 3 = DP AUX / I2C select A - D (GPIO functions 0x5a - 0x5d)
  bool psr_frame_lock = false;  // GPIO function 0x85
  uint8_t lcd_id = 0;
  uint8_t hotplug_function = 0; // GPIO function of the lowest hot-plug bit; 0 = no hot plug
  bool skip() const { return type == kConnectorSkip; }
};
// The table, used only when the DCB is 0x30 or later with a header of 0x16 bytes or more and the table is version 0x30 or 0x40.
[[nodiscard]] NvVbiosTableStatus parse_connector_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosConnectorTable* out);
[[nodiscard]] NvVbiosTableStatus read_connector(const NvVbiosRom& rom, const NvVbiosConnectorTable& table, uint8_t index,
                                                NvVbiosConnector* out);
// The GPIO function the hot-plug select's lowest set bit names (0x07, 0x08, 0x51, 0x52, 0x5e, 0x5f, 0x60), 0 for none.
uint8_t hotplug_gpio_function(uint8_t hotplug_select);

}  // namespace nv_vbios
}  // namespace hardware
