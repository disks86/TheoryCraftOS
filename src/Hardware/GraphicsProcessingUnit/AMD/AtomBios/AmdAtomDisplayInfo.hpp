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

// The display paths of atomfirmware images (docs/Hardware/AMD/AtomBios.md 12.5, and the path records of 12.16): displayobjectinfo 1.4 (v2
// paths with external encoders and encoder records) and 1.5 (v3 paths), their record lists, and the I2C line of an I2C record through
// gpio_pin_lut 2.1.
//
// Record offsets count from the start of the displayobjectinfo table. Every read is bounded by the image (the document does not say that the
// table's declared size covers the records), record lists end at type 0xFF, a size of 0 or after 256 records, and a record is used only when
// its size covers the structure expected for its type.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

inline constexpr uint32_t kMaxFwDisplayPaths = 32;
inline constexpr uint32_t kMaxFwRecords = 256;          // records walked per list
inline constexpr uint32_t kMaxBracketConnectors = 8;

// Bits of a connector caps record (23 on 1.4, 3 on 1.5).
inline constexpr uint32_t kConnectorCapInternalDisplay = 0x1;
inline constexpr uint32_t kConnectorCapInternalDisplayBacklight = 0x2;   // eDP with backlight
inline constexpr uint32_t kConnectorCapDpPlusPlusType2Only = 0x10;       // 1.5: DC takes it as "no DDC pin" (AUX only)

// The rates a connector speed record (type 4, 1.5) allows, from its maximum speed in Mbps (12.16).
struct AtomConnectorSpeed {
  uint32_t max_mbps = 0;
  bool hbr2 = false, hbr3 = false, hdmi_6g = false, uhbr10 = false, uhbr13_5 = false, uhbr20 = false;
};
AtomConnectorSpeed decode_connector_speed(uint32_t max_mbps);

// Bits of an encoder caps record (type 20, 1.4 only).
struct AtomEncoderCaps {
  uint32_t raw = 0;
  bool hbr2() const { return raw & 0x1; }           // also MST
  bool hbr2_enabled() const { return raw & 0x2; }
  bool hdmi_6g() const { return raw & 0x4; }
  bool hbr3() const { return raw & 0x8; }
  bool dp2() const { return raw & 0x10; }
  bool uhbr10() const { return raw & 0x20; }
  bool uhbr13_5() const { return raw & 0x40; }
  bool uhbr20() const { return raw & 0x80; }
  bool usb_c() const { return raw & 0x100; }
  uint32_t frl_bits() const { return raw & 0x1E00; }   // 0x200-0x1000: the FRL rate bits DC reads
};

// One slot of a bracket layout record (1.4: up to `conn_num` slots; 1.5 v2: at most one, with a mini-connector type).
struct AtomBracketSlot {
  uint16_t connector_object = 0;
  uint8_t connector_type = 0;
  uint8_t position = 0;
};
struct AtomBracketLayout {
  bool present = false;
  bool v2 = false;
  uint8_t length = 0, width = 0, connectors = 0;   // bracketlen, bracketwidth, conn_num
  uint8_t mini_type = 0;                           // v2
  uint8_t slot_count = 0;                          // slots the record's size holds (v1), at most kMaxBracketConnectors
  AtomBracketSlot slots[kMaxBracketConnectors];
};

struct AtomFwDisplayPath {
  uint16_t display_object = 0;        // the connector object id
  uint16_t encoder_object = 0;
  uint16_t ext_encoder_object = 0;    // 1.4
  uint16_t device_tag = 0;
  uint8_t priority = 0;               // 1.4
  uint16_t display_records = 0, encoder_records = 0, ext_encoder_records = 0;

  // Display object records (the first of each type).
  bool has_i2c = false;
  uint8_t i2c_id = 0, i2c_slave_address = 0;
  bool has_hpd = false;
  uint8_t hpd_pin_id = 0, hpd_plugged_state = 0;
  bool has_connector_caps = false;
  uint32_t connector_caps = 0;        // 1.4: DISP_CONNECTOR_CAPS (23, u32); 1.5: CONNECTOR_CAP (3, u16)
  bool has_speed = false;
  AtomConnectorSpeed speed;           // 1.5
  bool has_hpd_lut = false, has_aux_ddc_lut = false;
  uint8_t hpd_pin_map[8] = {}, aux_ddc_map[8] = {};
  bool has_forced_tmds = false;
  uint8_t max_tmds_clock_2_5mhz = 0;
  // Encoder records (1.4 only).
  bool has_encoder_caps = false;
  AtomEncoderCaps encoder_caps;
  // A bracket layout record in any of the path's lists.
  AtomBracketLayout bracket;
  bool record_limit_hit = false;      // a list reached kMaxFwRecords without an end record

  bool counts() const { return encoder_object != 0; }   // 12.5 step 2: only paths with an encoder count
};

// About 4 KB: allocate it, do not put it on a kernel stack.
struct AtomFwDisplayInfo {
  uint8_t crev = 0;                   // 4 or 5
  uint16_t supported_devices = 0;
  uint8_t declared = 0;               // number_of_path
  uint8_t count = 0;
  AtomFwDisplayPath paths[kMaxFwDisplayPaths];

  bool device_supported(uint16_t device_tag) const { return (supported_devices & device_tag) != 0; }
  uint32_t connector_count() const;
  // The first counting path with this connector (or encoder) object id; null when none.
  const AtomFwDisplayPath* find_by_connector(uint16_t object) const;
  const AtomFwDisplayPath* find_by_encoder(uint16_t object) const;
};

// Reads displayobjectinfo (master data 22) of an atomfirmware image. TableMissing when the master entry is 0; BadRevision for anything but
// 1.4 and 1.5 (DC then stops using the BIOS); TableMalformed for paths or records outside the image or more than kMaxFwDisplayPaths paths.
[[nodiscard]] AtomError read_display_object_info(const AmdAtomImage& image, AtomFwDisplayInfo* info);

// gpio_pin_lut 2.1 (content revision 1) entry matching an I2C record's id: the same hardware-capable bit, engine id and line mux.
struct AtomFwGpioPin {
  uint32_t register_index = 0;        // data_a_reg_index
  uint8_t bit_shift = 0, mask_bit_shift = 0, gpio_id = 0;
};
// TableMissing without gpio_pin_lut; BadRevision for a content revision other than 1; TableMalformed when no entry matches (12.5 step 4: a
// bad table).
[[nodiscard]] AtomError fw_i2c_pin(const AmdAtomImage& image, uint8_t i2c_id, AtomFwGpioPin* pin);

}  // namespace hardware::amd_atom
