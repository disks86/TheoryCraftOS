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

// The data tables of a legacy "COMBIOS" video BIOS (docs/Hardware/AMD/RadeonKmsCore.Combios.md, sections 1 to 5 and 9 to 12): the
// table pointers, the DDC lines and I2C buses, the PLL and integrated-system tables, the DAC, TV, panel and TMDS tables, the external
// TMDS location, the connector table with its per-board corrections and the built-in tables of boards without a usable ROM, the
// mobility power state, the thermal chip and the hard-coded EDID. The scripts (sections 6 and 8) and the memory size (4.3) are in
// AmdRadeonCombiosScripts.hpp.
//
// The image is untrusted: every read is bounds-checked, a table that runs past the end of the image is treated as absent (or the call
// fails), and nothing here touches a register except the panel read-back of section 5.3 (panel_from_registers). An AmdRadeonCombios
// holds a view of the image; the caller keeps the image alive (AmdRadeonBios::find fills a ByteBuffer that the family unit keeps for
// the device's lifetime).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// Section 2: every table the companion names. The first 34 are absolute (a word at header + p, in AmdRadeonCombiosTables.inc), the
// rest are found through another table.
enum class CombiosTable : uint8_t {
  AsicInit1, BiosSupport, DacProgramming, MaxColorDepth, CrtcInfo, PllInfo, TvInfo, DfpInfo, HwConfigInfo, MultimediaInfo, TvStdPatch,
  LcdInfo, MobileInfo, PllInit, MemConfig, SaveMask, HardcodedEdid, AsicInit2, ConnectorInfo, DynClk1, ReservedMem, ExtTmdsInfo,
  MemClkInfo, ExtDacInfo, MiscInfo, CrtInfo, IntegratedSystemInfo, ComponentVideoInfo, FanSpeedInfo, OverdriveInfo, OemInfo, DynClk2,
  PowerConnectorInfo, I2cInfo,
  // Relative tables.
  AsicInit3, AsicInit4, DetectedMem, AsicInit5, RamReset, Powerplay, Gpio, LcdDdcInfo, TmdsPower, TmdsPowerOn, TmdsPowerOff,
};
inline constexpr uint32_t kCombiosTableCount = static_cast<uint32_t>(CombiosTable::TmdsPowerOff) + 1;
const char* combios_table_name(CombiosTable table);

struct CombiosPointer {
  CombiosTable table;
  uint8_t header_offset;   // p: the pointer is the word at header + p, read only when p < the header size
};

// Section 3: the DDC line numbers of the tables.
enum class DdcLine : uint8_t { None = 0, Monid = 1, Dvi = 2, Vga = 3, Crt2 = 4, Lcd = 5, Gpio = 6 };

// An I2C bus as the display code drives it. A GPIO bus has the four functions (MASK, A = output value, EN = output enable, Y = input)
// each in a register with a clock and a data bit; on the DDC GPIO registers (0x60 to 0x6c) all four are the same register with
// different bits. The MM engine is the I2C_CNTL hardware engine (LegacyDisplay companion section 10.1), id 0xa0.
struct CombiosI2cBus {
  enum class Kind : uint8_t { None, Gpio, MmEngine };
  Kind kind = Kind::None;
  uint8_t id = 0;   // the DDC number the bus keeps (0xa0 for the MM engine)
  uint32_t mask_reg = 0, a_reg = 0, en_reg = 0, y_reg = 0;
  uint32_t mask_clk = 0, mask_data = 0, a_clk = 0, a_data = 0, en_clk = 0, en_data = 0, y_clk = 0, y_data = 0;
  bool valid() const { return kind != Kind::None; }
  bool operator==(const CombiosI2cBus& other) const;
};
inline constexpr uint8_t kMmI2cBusId = 0xa0;

// Section 4.1, the PLL table. Frequencies in 10 kHz units.
struct CombiosClockInfo {
  PllLimits p1pll, p2pll, spll, mpll;
  uint32_t default_mclk = 0, default_sclk = 0;
  uint32_t max_pixel_clock = 0;
};

// Section 5.2.
enum class TvStandard : uint8_t { Ntsc, Pal, PalM, Pal60, NtscJ, ScartPal };
struct TvDacAdjust {
  uint32_t ps2 = 0, pal = 0, ntsc = 0;   // TV_DAC_CNTL layout: bandgap << 16 | DAC adjust << 20
};

// Section 5.3. Timing in pixels and lines; the clock in 10 kHz.
struct PanelMode {
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint32_t clock = 0;
};
struct CombiosPanel {
  char name[25] = {};                 // the 24-byte name, NUL-terminated
  uint32_t width = 0, height = 0;
  uint32_t power_delay_ms = 0;
  uint32_t vcc_delay_ms = 0;
  uint32_t ref_divider = 0, post_divider = 0, fb_divider = 0;   // post_divider is the divider (1, 2, 3, 4, 6, 8, 12, 16), not a code
  bool use_bios_dividers = false;
  uint32_t digon_delay = 0, blon_delay = 0;                     // LVDS_SS_GEN_CNTL units (4 bits each)
  uint32_t lvds_gen_cntl = 0;
  bool has_mode = false;                                        // a timing record matched the size
  PanelMode mode;
  bool from_registers = false;                                  // no LCD_INFO: read back from the firmware's settings
};

// Section 5.4 and LegacyDisplay 8.1: up to 4 entries of {maximum clock (10 kHz, 0xffffffff "any"), TMDS_PLL_CNTL value}; a zero
// frequency ends the table.
struct TmdsPllTable {
  struct Entry {
    uint32_t freq = 0, value = 0;
  };
  Entry entries[4];
};

// Section 6: where the external TMDS transmitter is.
struct ExternalTmds {
  bool present = false;
  uint8_t slave = 0;           // 7-bit address
  CombiosI2cBus bus;
  bool dual_link = false;
};

// Section 9: connectors. The devices are the ATOM device bits of AmdRadeonScratch.hpp.
enum class ConnectorKind : uint8_t { None, Vga, DviI, DviD, Lvds, SVideo, Composite };
enum class ConnectorObject : uint8_t { None, Vga, SingleLinkDviI, DualLinkDviI, SingleLinkDviD, DualLinkDviD, Lvds, SVideo };
enum class HpdPin : uint8_t { None, Hpd1, Hpd2 };
enum class BoardTable : uint8_t {
  None, Generic, Ibook, PowerbookExternal, PowerbookInternal, PowerbookVga, MiniExternal, MiniInternal, ImacG5Isight, Emac, Rn50Power,
  MacX800, MacG59600, Sam440ep, MacG4Silver, SunXvr300,
};
struct BuiltinConnector {
  BoardTable board;
  uint8_t id;
  ConnectorKind kind;
  uint32_t devices;
  DdcLine ddc;
  HpdPin hpd;
  ConnectorObject object;
};
struct CombiosConnector {
  uint8_t id = 0;                  // the table index (0 to 3), 5 for the LVDS panel, 6 for the S-video output
  ConnectorKind kind = ConnectorKind::None;
  ConnectorObject object = ConnectorObject::None;
  uint32_t devices = 0;
  HpdPin hpd = HpdPin::None;
  CombiosI2cBus ddc;               // kind None: no DDC line
};
struct CombiosConnectors {
  static constexpr uint32_t kMax = 8;
  CombiosConnector items[kMax];
  uint32_t count = 0;
  bool add(const CombiosConnector& connector);
};

// What decides the built-in table (section 9.1). The Mac and RN50 matches apply only when the kernel was built for those machines,
// which the caller says through `powerpc_mac` and `powerpc64`.
struct BoardIdentity {
  const char* machine = nullptr;        // the Open Firmware machine model ("PowerBook5,4"), or null
  const char* of_node_name = nullptr;   // the Open Firmware node name of the device ("SUNW,XVR-300"), or null
  bool powerpc_mac = false;
  bool powerpc64 = false;
};

// Section 10: the battery state of the mobility table.
struct CombiosPowerState {
  uint32_t mclk = 0, sclk = 0;           // 10 kHz
  bool voltage_gpio = false;             // the voltage is switched by a GPIO
  uint32_t gpio_reg = 0;                 // byte offset
  uint32_t gpio_bit = 0;
  bool gpio_active_high = false;
  uint32_t voltage_delay_us = 0;
  uint32_t pcie_lanes = 16;
};

// Section 11.
enum class ThermalController : uint8_t { None, Lm63, Adm1032, F75375 };
struct CombiosThermal {
  ThermalController controller = ThermalController::None;
  CombiosI2cBus bus;
  uint8_t address = 0;   // 7-bit
};

enum class CombiosStatus : uint8_t {
  Ok,
  Absent,        // the table is not in this ROM
  Truncated,     // the table runs past the end of the image
  Invalid,       // the table is there but its content is not usable (revision, checksum)
};

class AmdRadeonCombios {
 public:
  // `image` is the whole ROM; `header_offset` the BIOS header H (BiosImageInfo::header_offset). valid() is false when the header size
  // byte at H + 6 is outside the image.
  AmdRadeonCombios(ConstByteView image, uint32_t header_offset, const AmdRadeonChip& chip);
  bool valid() const { return valid_; }
  const AmdRadeonChip& chip() const { return chip_; }
  ConstByteView image() const { return image_; }

  // Section 2: the offset of a table in the image, 0 when absent (pointer 0, pointer not inside the header, or outside the image).
  uint32_t table(CombiosTable which) const;

  // Bounds-checked reads of the image (false past the end).
  [[nodiscard]] bool u8(uint32_t offset, uint8_t* out) const;
  [[nodiscard]] bool u16(uint32_t offset, uint16_t* out) const;
  [[nodiscard]] bool u32(uint32_t offset, uint32_t* out) const;

  // --- Section 3: DDC lines and I2C buses.
  // The bus of a DDC line on this chip (masks of the GPIOPAD/MDGPIO sets: `clock_mask`/`data_mask`, or the defaults 0x2000/0x80 when 0).
  CombiosI2cBus ddc_bus(DdcLine line, uint32_t clock_mask = 0, uint32_t data_mask = 0) const {
    return ddc_bus_of(chip_, line, clock_mask, data_mask);
  }
  static CombiosI2cBus ddc_bus_of(const AmdRadeonChip& chip, DdcLine line, uint32_t clock_mask = 0, uint32_t data_mask = 0);
  static CombiosI2cBus mm_engine_bus();
  // The GPIOPAD bus of the I2C_INFO table (block id 0x88); kind None when there is none.
  CombiosI2cBus i2c_info_bus() const;
  // The buses created at start-up, in order (at most 6).
  uint32_t startup_buses(CombiosI2cBus (&out)[6]) const;

  // --- Section 4.
  [[nodiscard]] CombiosStatus clock_info(CombiosClockInfo* out) const;
  bool sideport_memory() const;   // 4.2: an IGP other than RS400 whose INTEGRATED_SYSTEM_INFO has a non-zero word at +4

  // --- Section 5.
  uint32_t primary_dac_adjust() const;                     // 5.1, with the defaults and the two forced boards
  [[nodiscard]] CombiosStatus tv_standard(TvStandard* standard, uint32_t* reference_clock) const;   // 5.2: Invalid unless byte +6 is 'T'
  TvDacAdjust tv_dac_adjust() const;                       // 5.2, with the per-family defaults
  static TvDacAdjust default_tv_dac_adjust(const AmdRadeonChip& chip);
  [[nodiscard]] CombiosStatus panel(CombiosPanel* out) const;               // 5.3 from LCD_INFO
  // 5.3 without LCD_INFO: the panel as the firmware left the registers.
  static void panel_from_registers(AmdRadeonRegisterAccess& access, CombiosPanel* out);
  [[nodiscard]] CombiosStatus panel_ddc(CombiosI2cBus* out) const;          // 5.3, LCD_DDC_INFO
  // 5.4: the BIOS TMDS PLL table, or the LegacyDisplay 8.1 defaults (`from_bios` says which).
  TmdsPllTable tmds_pll_table(bool* from_bios = nullptr) const;
  static TmdsPllTable default_tmds_pll_table(const AmdRadeonChip& chip);

  // --- Section 6.
  ExternalTmds external_tmds(bool powerpc_mac = false) const;

  // --- Section 9.
  // The connectors from the ROM (CONNECTOR_INFO with its corrections, or the DFP/CRT fallback) plus the LVDS and S-video additions.
  // False when the ROM has none of CONNECTOR_INFO, DFP_INFO and CRT_INFO: the caller then uses builtin_connectors().
  [[nodiscard]] bool connectors(CombiosConnectors* out) const;
  // 9.1.
  static BoardTable choose_board_table(const AmdRadeonChip& chip, const BoardIdentity& identity);
  static void builtin_connectors(const AmdRadeonChip& chip, BoardTable table, CombiosConnectors* out);
  // The Mac laptop boards whose LVDS needs BL_MOD_EN (LegacyDisplay 5).
  static bool mac_laptop_board(BoardTable table);

  // --- Section 10, 11, 12.
  [[nodiscard]] CombiosStatus power_state(CombiosPowerState* out) const;
  [[nodiscard]] CombiosStatus thermal(CombiosThermal* out) const;
  // The hard-coded EDID: the whole block (128 * (extensions + 1) bytes) when its header and every block's checksum are right.
  [[nodiscard]] CombiosStatus hardcoded_edid(ConstByteView* out) const;
  static bool edid_valid(ConstByteView edid);

 private:
  uint32_t relative(uint32_t base, uint32_t offset) const;
  bool connector_from_word(uint32_t index, uint16_t word, CombiosConnector* out) const;
  void add_lvds_and_tv(CombiosConnectors* out) const;

  ConstByteView image_;
  AmdRadeonChip chip_;
  uint32_t header_ = 0;
  uint8_t header_size_ = 0;
  bool valid_ = false;
};

}  // namespace hardware::amd_radeon
