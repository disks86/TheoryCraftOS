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

// The tables the DCB header points to (docs/Hardware/Nvidia/VideoBios.md section 6): the GPIO table (every entry format, the DCB 2.2
// pointer and the fixed TV-DAC GPIO, the iMac G4 quirk), the external GPIO (XPIO) master and specific tables, the I2C (CCB) table with its
// defaults and the BMP fall-back, the external device table, the spread spectrum table, the HDTV translation table and the switched
// outputs table.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"

namespace hardware {
namespace nv_vbios {

// --- GPIO table --------------------------------------------------------------------------------------------------------------------------

// GPIO functions named by the document (section 6, "GPIO table").
inline constexpr uint8_t kGpioPanelPower = 0x01, kGpioHotplugA = 0x07, kGpioHotplugB = 0x08, kGpioFan = 0x09, kGpioTvDac0 = 0x0c,
                         kGpioPowerEvent = 0x10, kGpioTvDac1 = 0x2d, kGpioFanTach = 0x3d, kGpioPowerAlert = 0x4c,
                         kGpioExternalPowerLow = 0x79, kGpioVoltagePwm = 0x81, kGpioLogoLed = 0x84, kGpioUnused = 0xff;

struct NvVbiosGpioTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
  uint16_t xpio_master = 0;   // GPIO 4.0/4.1 header +4 (header of 6 bytes or more): external GPIO master table
};

struct NvVbiosGpioEntry {
  uint8_t index = 0;
  uint32_t raw = 0;            // the u16 or u32 word
  uint8_t extra = 0;           // GPIO 4.1: byte +4
  uint8_t line = 0, function = kGpioUnused;
  uint8_t log[2] = {0, 0};     // drive for logical state 0 / 1: bit 0 = out, bit 1 = D (1 = input / tristate)
  bool param = false;          // bit 15 (below 0x40) or bit 31: PWM pin
  bool default_state = false;  // v0x40 bit 24, v0x41 bit 7: the state at reset
  uint8_t unk0 = 0, unk1 = 0;  // v0x40 bits 25, 26; v0x41 output (23:16) and input (28:24) hardware select
  // GPIO 4.1 only.
  bool lock_pin_io = false, gsync = false;
  uint8_t lock_pin = 0x0f;
  bool unused() const { return function == kGpioUnused; }
};

// From the DCB header (3.0+ +0x0a, or the DCB 2.2 pointer). Versions below 0x30 have a 3-byte header (count +2, entry length +1); 0x30 -
// 0x41 the usual one; later versions are unknown.
[[nodiscard]] NvVbiosTableStatus parse_gpio_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosGpioTable* out);
[[nodiscard]] NvVbiosTableStatus read_gpio_entry(const NvVbiosRom& rom, const NvVbiosGpioTable& table, uint8_t index, NvVbiosGpioEntry* out);
// Decodes one entry of a table version from its bytes (u16, u32, or u32 + u8).
void decode_gpio_entry(uint8_t version, uint32_t raw, uint8_t extra, NvVbiosGpioEntry* out);

// The first entry with `function` (and `line`, unless it is 0xff). Without one: function 0x0c on DCB 2.2 - 2.x takes the DCB's fixed
// TV-DAC GPIO; then the iMac G4 (10de:0189, subsystem 10de:0010) gets line 4, active high. Absent when none applies.
[[nodiscard]] NvVbiosTableStatus find_gpio(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, const NvVbiosGpioTable& table,
                                           const NvVbiosPciIds& ids, uint8_t function, uint8_t line, NvVbiosGpioEntry* out);

// --- External GPIO (XPIO) tables ---------------------------------------------------------------------------------------------------------

struct NvVbiosXpioTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
  uint8_t type = 0;            // expander type (0 = skip)
  uint8_t address8 = 0;        // 8-bit I2C address
  uint8_t interrupt = 0;       // 0 none, 1 through the GPU GPIO with function 99
  bool secondary_bus = false;
};
inline constexpr uint32_t kMaxXpioTables = 8;
struct NvVbiosXpioMaster {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
};
[[nodiscard]] NvVbiosTableStatus parse_xpio_master(const NvVbiosRom& rom, const NvVbiosGpioTable& gpio, NvVbiosXpioMaster* out);
// Specific table `index` of the master: Absent for a 0 pointer or an expander type of 0.
[[nodiscard]] NvVbiosTableStatus read_xpio_table(const NvVbiosRom& rom, const NvVbiosXpioMaster& master, uint8_t index,
                                                 NvVbiosXpioTable* out);
// Entry `index` in the internal GPIO entry format (version 0x40). Absent for function 0.
[[nodiscard]] NvVbiosTableStatus read_xpio_entry(const NvVbiosRom& rom, const NvVbiosXpioTable& table, uint8_t index, NvVbiosGpioEntry* out);

// --- I2C (CCB) table ---------------------------------------------------------------------------------------------------------------------

enum class NvVbiosCcbType : uint8_t {
  Unused,
  Nv04BitBang,   // type 0: CRTC drive / sense indexes
  Nv4eBitBang,   // type 4: register 0x600800 + offset
  NvioBitBang,   // type 5: port, optionally sharing the pad with an AUX port
  NvioAux,       // type 6: AUX port, optionally sharing the pad with I2C
  Pmgr,          // CCB 4.1: I2C port and AUX port in the I2C controller block
};

struct NvVbiosCcbTable {
  uint32_t address = 0;
  uint8_t dcb_version = 0;
  uint8_t version = 0;          // CCB version (byte +0, DCB 3.0+); 0 below DCB 3.0
  uint8_t header_length = 0, entry_count = 0, entry_length = 0;
  uint8_t primary = 2, secondary = 2;   // default buses (index 2 for both without a CCB 3.0 header)
};

struct NvVbiosCcbEntry {
  uint8_t index = 0;
  uint32_t raw = 0;
  NvVbiosCcbType type = NvVbiosCcbType::Unused;
  bool from_bmp = false;          // made from the BMP fall-back
  uint8_t drive = 0, sense = 0;   // Nv04BitBang: CRTC indexes
  uint8_t nv4e_offset = 0;        // Nv4eBitBang: register 0x600800 + offset
  uint8_t port = 0;               // NvioBitBang / NvioAux: I2C or AUX port; Pmgr: I2C port (0x1f = none)
  uint8_t aux_port = 0x1f;        // Pmgr: AUX port (0x1f = none)
  bool shared = false;            // the pad is shared
  uint8_t shared_port = 0;        // NvioBitBang: the AUX port that shares it; NvioAux: the I2C port
  // The DCB specification's reading of the entry (CCB 4.0: access method 31:24, speed 7:4; CCB 4.1: speed 31:28).
  uint8_t access_method = 0, speed = 0;
  uint32_t nv4e_register() const { return 0x600800u + nv4e_offset; }
};
// I2C speed code (CCB 4.0/4.1) -> kHz; 0 for "default" or a reserved code.
uint32_t ccb_speed_khz(uint8_t code);

[[nodiscard]] NvVbiosTableStatus parse_ccb_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosCcbTable* out);
// Entry `index`; when the CCB has no usable entry for index 0 or 1 and `bmp` is given, the BMP fall-back (type 0 with the BMP's CRTC
// indexes, defaults 0x3f/0x3e and 0x37/0x36). Absent for an unused entry or an index beyond the table.
[[nodiscard]] NvVbiosTableStatus read_ccb_entry(const NvVbiosRom& rom, const NvVbiosCcbTable& table, const NvVbiosBmp* bmp, uint8_t index,
                                                NvVbiosCcbEntry* out);

// --- External device table ---------------------------------------------------------------------------------------------------------------

// (kExtdevIna219/209/3221 are in NvVbiosPerf.hpp, beside the current-sensor table.)
inline constexpr uint8_t kExtdevLm89 = 0x02, kExtdevVt1103m = 0x40, kExtdevPx3540 = 0x41, kExtdevVt1105m = 0x42, kExtdevAdt7473 = 0x70,
                         kExtdevHdcpEeprom = 0x90, kExtdevUnused = 0xff;
struct NvVbiosExtdevTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
  bool no_probe = false;   // version 0x40, header of 5 or more: +4 bit 0
};
struct NvVbiosExtdevEntry {
  uint8_t index = 0;
  uint8_t type = kExtdevUnused, address8 = 0;
  bool secondary_bus = false;
  uint8_t write_privilege = 0, read_privilege = 0;   // entry of 4 bytes or more
};
[[nodiscard]] NvVbiosTableStatus parse_extdev_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosExtdevTable* out);
[[nodiscard]] NvVbiosTableStatus read_extdev_entry(const NvVbiosRom& rom, const NvVbiosExtdevTable& table, uint8_t index,
                                                   NvVbiosExtdevEntry* out);
// The first entry of `type`.
[[nodiscard]] NvVbiosTableStatus find_extdev(const NvVbiosRom& rom, const NvVbiosExtdevTable& table, uint8_t type, NvVbiosExtdevEntry* out);

// --- Spread spectrum, HDTV translation, switched outputs ---------------------------------------------------------------------------------

struct NvVbiosSimpleTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
};

struct NvVbiosSpreadSpectrum {
  uint8_t index = 0;
  bool valid = false;
  uint8_t source = 0;          // 0 internal VPLL 0, 1 internal VPLL 1, 2 external, 3 the PLL itself
  uint8_t dcb_index = 0;
  uint8_t deviation = 0;       // 0.05 % steps
  bool down_spread = false;
  // The spread the VPLL applies, in units of 0.01 % (0 unless the source is the PLL itself): centre spread spans twice the deviation.
  uint32_t span_hundredths_percent() const;
};
inline constexpr uint32_t kSpreadModulationHz = 33000;
[[nodiscard]] NvVbiosTableStatus parse_spread_spectrum_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosSimpleTable* out);
[[nodiscard]] NvVbiosTableStatus read_spread_spectrum(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t index,
                                                      NvVbiosSpreadSpectrum* out);
// The valid entry for DCB output `dcb_index`.
[[nodiscard]] NvVbiosTableStatus find_spread_spectrum(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t dcb_index,
                                                      NvVbiosSpreadSpectrum* out);

[[nodiscard]] NvVbiosTableStatus parse_hdtv_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosSimpleTable* out);
// The HD standard (0 576i ... 8 1080p24) for the state of the two HD-dongle strap GPIOs (`strap_state` = gpio1 << 1 | gpio0).
[[nodiscard]] NvVbiosTableStatus hdtv_standard(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t strap_state, uint8_t* out);

struct NvVbiosSwitchGpio {
  bool used = false, external = false, state = false;
  uint8_t gpio = 0x1f;
};
struct NvVbiosSwitchedOutput {
  uint8_t index = 0, dcb_index = 0;
  NvVbiosSwitchGpio select, detect_switch, detect_load, ddc_switch;
};
[[nodiscard]] NvVbiosTableStatus parse_switched_outputs_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosSimpleTable* out);
[[nodiscard]] NvVbiosTableStatus read_switched_output(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t index,
                                                      NvVbiosSwitchedOutput* out);

}  // namespace nv_vbios
}  // namespace hardware
