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

// Display objects of legacy images (docs/Hardware/AMD/AtomBios.md 12.1 object ids, 12.2 the Object_Header display paths, 12.3 the DDC/I2C
// lines of GPIO_I2C_Info and bit-banging them, 12.4 hot-plug detect through GPIO_Pin_LUT).
//
// The Object_Header's sub-tables (connector, router and encoder object tables, the display path table, source/destination lists, records)
// are reached through u16 offsets from the start of the Object_Header table. Every read is checked against the image; the walk does not
// assume that the table's declared size covers the sub-tables (the document does not say that it does), and every count and size the image
// gives is bounded, so a corrupted table ends the walk with TableMalformed instead of reading outside the image or looping.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.1 object ids

enum class AtomObjectType : uint8_t { None = 0, Gpu = 1, Encoder = 2, Connector = 3, Router = 4, DisplayPath = 6, Generic = 7 };

struct AtomObjectId {
  uint8_t id = 0;        // bits 7:0
  uint8_t enum_id = 0;   // bits 10:8 (1-based instance)
  uint8_t type = 0;      // bits 14:12
  bool valid = false;    // false when reserved bit 11 or 15 is set
};
constexpr AtomObjectId decode_object_id(uint16_t raw) {
  AtomObjectId o;
  o.id = static_cast<uint8_t>(raw & 0x00FF);
  o.enum_id = static_cast<uint8_t>((raw & 0x0700) >> 8);
  o.type = static_cast<uint8_t>((raw & 0x7000) >> 12);
  o.valid = (raw & 0x8800) == 0;
  return o;
}

// 12.2 step 3: the connector type of a connector object id.
// DviA comes only from SupportedDevicesInfo (12.2.1); the object table has no DVI-A connector.
enum class AtomConnectorType : uint8_t { Unknown, DviI, DviD, Vga, Composite, Svideo, Din9, HdmiA, HdmiB, Lvds, DisplayPort, Edp, DviA };
// Unknown for "unknown" entries and for ids beyond the table (21); `known` false for ids beyond it.
AtomConnectorType connector_type_of(uint8_t object_id, bool* known = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.3 DDC and I2C lines

struct AtomI2cLine {
  uint8_t id = 0;                     // sucI2cId: the line's id as records name it
  uint8_t line_mux = 0, engine_id = 0;
  bool hw_capable = false;            // the hardware I2C engine can drive it (ProcessI2cChannelTransaction)
  bool mm_engine = false;             // id 0xA0: served by the "MM" I2C engine rather than a GPIO pair
  // Dword register indices and bit shifts of the clock and data lines.
  uint16_t clk_mask_reg = 0, clk_en_reg = 0, clk_y_reg = 0, clk_a_reg = 0;
  uint16_t data_mask_reg = 0, data_en_reg = 0, data_y_reg = 0, data_a_reg = 0;
  uint8_t clk_mask_shift = 0, clk_en_shift = 0, clk_y_shift = 0, clk_a_shift = 0;
  uint8_t data_mask_shift = 0, data_en_shift = 0, data_y_shift = 0, data_a_shift = 0;
};

// 12.15 GPIO_I2C_Info fix-ups radeon applies to every entry as it is read, by chip:
//   R4xx (R420, R423, RV410): an entry whose clock mask register is 0x18, 0x19 or 0x1A gets clock mask shift 0x19 and data mask shift 0x18;
//   Dce4: entry 7 with clock mask register 0x1936 and line id 0 gets line id 0x97 and data mask/enable/Y/A shifts of 8;
//   Dce3: entry 4 with clock mask register 0x1FDA and line id 0x94 gets line id 0x14 (not hardware-capable).
// The line mux, engine id and hardware-capable bit are derived from the id after the fix-up.
enum class AtomI2cFixup : uint8_t { None, R4xx, Dce3, Dce4 };

// The number of entries of GPIO_I2C_Info ((size - 4) / 27); 0 when the table is absent.
uint32_t i2c_line_count(const AmdAtomImage& image);
// Entry `index` (valid or not: `valid` tells whether its clock mask register is non-zero).
[[nodiscard]] AtomError i2c_line_at(const AmdAtomImage& image, uint32_t index, AtomI2cFixup fixup, AtomI2cLine* line, bool* valid);
[[nodiscard]] inline AtomError i2c_line_at(const AmdAtomImage& image, uint32_t index, AtomI2cLine* line, bool* valid) {
  return i2c_line_at(image, index, AtomI2cFixup::None, line, valid);
}
// The first valid entry whose sucI2cId (after the fix-up) is `id`. TableMissing when there is no table, BadArgument when no valid entry has
// the id.
[[nodiscard]] AtomError find_i2c_line(const AmdAtomImage& image, uint8_t id, AtomI2cFixup fixup, AtomI2cLine* line);
[[nodiscard]] inline AtomError find_i2c_line(const AmdAtomImage& image, uint8_t id, AtomI2cLine* line) {
  return find_i2c_line(image, id, AtomI2cFixup::None, line);
}

// Software DDC over one line's GPIO registers (12.3, amdgpu's bit-banging). The register spaces go through the interpreter host's MMIO
// callbacks (dword indices in the display block's GPIO range). Not thread-safe: the caller holds the line's lock for a whole transfer.
class AmdAtomGpioI2c {
 public:
  AmdAtomGpioI2c(IAmdAtomHost& host, const AtomI2cLine& line) : host_(host), line_(line) {}
  // Before a transfer: on a hardware-capable line clear bit 16 of the clock mask register (pads to DDC mode); clear the line bits in both A
  // registers and both enable registers; then set them in both mask registers (software control).
  void prepare();
  // Drive a line low (enable set, A is 0) or release it (enable cleared).
  void set_clock(bool high) { drive(line_.clk_en_reg, line_.clk_en_shift, !high); }
  void set_data(bool high) { drive(line_.data_en_reg, line_.data_en_shift, !high); }
  // Sense a line through its Y register.
  bool clock() { return (host_.read_register(line_.clk_y_reg) >> line_.clk_y_shift) & 1u; }
  bool data() { return (host_.read_register(line_.data_y_reg) >> line_.data_y_shift) & 1u; }
  // After a transfer: clear both mask bits again.
  void finish();

  static constexpr uint32_t kDdcPadBit = 1u << 16;

 private:
  void drive(uint16_t reg, uint8_t shift, bool low);
  void update(uint16_t reg, uint32_t clear, uint32_t set);
  IAmdAtomHost& host_;
  AtomI2cLine line_;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.4 hot-plug detect

// Looks the GPIO id of an HPD record up in GPIO_Pin_LUT; when its register is the display block's HPD GPIO register (`hpd_register`, a dword
// index: DC_GPIO_HPD_A on DCE), the bit selects HPD1-6 (bits 0, 8, 16, 24, 26, 28). *pin is 0 (no HPD) for any other bit or register, or when
// no entry has the id. TableMissing when the table is absent.
[[nodiscard]] AtomError hpd_pin_of(const AmdAtomImage& image, uint8_t gpio_id, uint32_t hpd_register, uint8_t* pin);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.2 display paths

inline constexpr uint32_t kMaxDisplayPaths = 32;
inline constexpr uint32_t kMaxPathObjects = 8;   // graphic objects (encoders and routers) along one path

struct AtomPathEncoder {
  uint16_t object = 0;
  bool linkb = false;              // enum id 2: link B of its PHY
  bool found = false;              // the encoder object table has it
  bool has_cap_record = false;
  bool hbr2_capable = false, hbr2_enabled = false;   // encoder-capability record (type 20) bits 0 and 1
};

struct AtomPathRouter {
  uint16_t object = 0;
  bool found = false;
  uint8_t position = 0xFF;         // the connector's index among the router's destinations (0xFF: not among them)
  bool has_i2c = false;
  uint8_t i2c_line = 0, i2c_address = 0;   // address as a 7-bit address (ucI2CAddr >> 1)
  bool has_ddc_mux = false, has_cd_mux = false;
  uint8_t ddc_mux_type = 0, ddc_mux_pin = 0, ddc_mux_state = 0;
  uint8_t cd_mux_type = 0, cd_mux_pin = 0, cd_mux_state = 0;
};

struct AtomDisplayPath {
  uint16_t device_tag = 0;         // one ATOM_DEVICE_*_SUPPORT bit
  uint16_t connector_object = 0;
  uint16_t gpu_object = 0;
  AtomConnectorType connector_type = AtomConnectorType::Unknown;
  uint8_t encoder_count = 0, router_count = 0;
  AtomPathEncoder encoders[kMaxPathObjects];
  AtomPathRouter routers[kMaxPathObjects];
  bool has_ddc = false;
  uint8_t ddc_line = 0;            // sucI2cId of the connector's I2C record (look it up with find_i2c_line)
  bool has_hpd = false;
  uint8_t hpd_gpio_id = 0, plugged_pin_state = 0;   // look the id up with hpd_pin_of
};

// About 6 KB: allocate it (UniquePointer), do not put it on a kernel stack.
struct AtomDisplayPaths {
  uint16_t device_support = 0;
  uint8_t declared = 0;            // ucNumOfDispPath
  uint8_t count = 0;
  uint8_t skipped = 0;             // paths dropped by 12.2 steps 2-3 (unsupported or TV/CV tags, unknown or invalid connector)
  AtomDisplayPath paths[kMaxDisplayPaths];
};

// Walks the Object_Header (frev 1, crev 2 or later). BadRevision for crev < 2; TableMalformed for a structure outside the image, a path whose
// size is below 8 or carries more than kMaxPathObjects objects, or more than kMaxDisplayPaths usable paths.
[[nodiscard]] AtomError read_display_paths(const AmdAtomImage& image, AtomDisplayPaths* paths);

}  // namespace hardware::amd_atom
