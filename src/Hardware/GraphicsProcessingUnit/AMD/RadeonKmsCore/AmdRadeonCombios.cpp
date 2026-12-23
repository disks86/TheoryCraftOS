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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyRegisters.hpp"

namespace hardware::amd_radeon {

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosTables.inc"

namespace {

namespace lr = legacy::radeon_reg;

// Section 3: the DDC GPIO registers and the two GPIO sets.
constexpr uint32_t kGpioVgaDdc = 0x60, kGpioDviDdc = 0x64, kGpioMonid = 0x68, kGpioCrt2Ddc = 0x6c;
constexpr uint32_t kDdcAClk = 0x2, kDdcAData = 0x1, kDdcYClk = 0x200, kDdcYData = 0x100, kDdcEnClk = 0x20000, kDdcEnData = 0x10000,
                   kDdcMaskClk = 0x2000000, kDdcMaskData = 0x1000000;
constexpr uint32_t kGpioSetClk = 0x2000, kGpioSetData = 0x80;
constexpr uint8_t kI2cInfoGpiopadBlock = 136;

// Section 5.3: LVDS_GEN_CNTL bits built from the panel set-up flags.
constexpr uint32_t kLvdsFullBacklight = 0xff00, kLvdsPanelFormat = 0x8, kLvdsPanelType = 0x4, kLvds2Grey = 0x10, kLvds4Grey = 0x20,
                   kLvdsFpPolLow = 0x100000, kLvdsLpPolLow = 0x200000, kLvdsDtmPolLow = 0x400000, kLvdsBlClkSel = 0x20000,
                   kLvdsHsyncDelayMask = 0xf0000000;
constexpr uint32_t kPanelVccDelayMax = 2000;
constexpr uint32_t kPanelTimingRecords = 32;
constexpr uint32_t kPanelFirmwareDefaultDiv = 0x1bb, kPanelFirmwareDefaultMask = 0x707ff;
// The legacy post-divider codes of 12.2 (bits 18:16 of the PPLL divider register), indexed by code.
constexpr uint32_t kLegacyPostDividers[8] = {1, 2, 4, 8, 3, 16, 6, 12};

constexpr uint32_t kEdidBlock = 128;
constexpr uint8_t kEdidHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};

bool equal(const char* a, const char* b) {
  if (a == nullptr || b == nullptr) [[unlikely]] return false;
  while (*a != 0 && *a == *b) ++a, ++b;
  return *a == *b;
}
bool starts_with(const char* text, const char* prefix) {
  if (text == nullptr) return false;
  while (*prefix != 0) {
    if (*text != *prefix) return false;
    ++text, ++prefix;
  }
  return true;
}

CombiosI2cBus ddc_register_bus(uint32_t reg, uint8_t id) {
  CombiosI2cBus bus;
  bus.kind = CombiosI2cBus::Kind::Gpio;
  bus.id = id;
  bus.mask_reg = bus.a_reg = bus.en_reg = bus.y_reg = reg;
  bus.mask_clk = kDdcMaskClk, bus.mask_data = kDdcMaskData;
  bus.a_clk = kDdcAClk, bus.a_data = kDdcAData;
  bus.en_clk = kDdcEnClk, bus.en_data = kDdcEnData;
  bus.y_clk = kDdcYClk, bus.y_data = kDdcYData;
  return bus;
}

CombiosI2cBus gpio_set_bus(bool gpiopad, uint8_t id, uint32_t clock_mask, uint32_t data_mask) {
  CombiosI2cBus bus;
  bus.kind = CombiosI2cBus::Kind::Gpio;
  bus.id = id;
  bus.mask_reg = gpiopad ? lr::kRadeonGpiopadMask : lr::kRadeonMdgpioMask;
  bus.a_reg = gpiopad ? lr::kRadeonGpiopadA : lr::kRadeonMdgpioA;
  bus.en_reg = gpiopad ? lr::kRadeonGpiopadEn : lr::kRadeonMdgpioEn;
  bus.y_reg = gpiopad ? lr::kRadeonGpiopadY : lr::kRadeonMdgpioY;
  const uint32_t clk = clock_mask != 0 ? clock_mask : kGpioSetClk;
  const uint32_t data = data_mask != 0 ? data_mask : kGpioSetData;
  bus.mask_clk = bus.a_clk = bus.en_clk = bus.y_clk = clk;
  bus.mask_data = bus.a_data = bus.en_data = bus.y_data = data;
  return bus;
}

bool r100_or_r200(const AmdRadeonChip& chip) { return chip.is(Family::R100) || chip.is(Family::R200); }

}  // namespace

const char* combios_table_name(CombiosTable table) {
  static constexpr const char* kNames[kCombiosTableCount] = {
      "ASIC_INIT_1", "BIOS_SUPPORT", "DAC_PROGRAMMING", "MAX_COLOR_DEPTH", "CRTC_INFO", "PLL_INFO", "TV_INFO", "DFP_INFO",
      "HW_CONFIG_INFO", "MULTIMEDIA_INFO", "TV_STD_PATCH", "LCD_INFO", "MOBILE_INFO", "PLL_INIT", "MEM_CONFIG", "SAVE_MASK",
      "HARDCODED_EDID", "ASIC_INIT_2", "CONNECTOR_INFO", "DYN_CLK_1", "RESERVED_MEM", "EXT_TMDS_INFO", "MEM_CLK_INFO", "EXT_DAC_INFO",
      "MISC_INFO", "CRT_INFO", "INTEGRATED_SYSTEM_INFO", "COMPONENT_VIDEO_INFO", "FAN_SPEED_INFO", "OVERDRIVE_INFO", "OEM_INFO",
      "DYN_CLK_2", "POWER_CONNECTOR_INFO", "I2C_INFO", "ASIC_INIT_3", "ASIC_INIT_4", "DETECTED_MEM", "ASIC_INIT_5", "RAM_RESET",
      "POWERPLAY", "GPIO", "LCD_DDC_INFO", "TMDS_POWER", "TMDS_POWER_ON", "TMDS_POWER_OFF"};
  const uint32_t index = static_cast<uint32_t>(table);
  return index < kCombiosTableCount ? kNames[index] : "?";
}

bool CombiosI2cBus::operator==(const CombiosI2cBus& other) const {
  return kind == other.kind && id == other.id && mask_reg == other.mask_reg && a_reg == other.a_reg && en_reg == other.en_reg &&
         y_reg == other.y_reg && mask_clk == other.mask_clk && mask_data == other.mask_data && a_clk == other.a_clk &&
         a_data == other.a_data && en_clk == other.en_clk && en_data == other.en_data && y_clk == other.y_clk && y_data == other.y_data;
}

bool CombiosConnectors::add(const CombiosConnector& connector) {
  if (count >= kMax) [[unlikely]] return false;
  items[count++] = connector;
  return true;
}

AmdRadeonCombios::AmdRadeonCombios(ConstByteView image, uint32_t header_offset, const AmdRadeonChip& chip)
    : image_(image), chip_(chip), header_(header_offset) {
  uint8_t size = 0;
  valid_ = header_offset != 0 && u8(header_offset + 6, &size);
  header_size_ = valid_ ? size : 0;
}

bool AmdRadeonCombios::u8(uint32_t offset, uint8_t* out) const {
  uint8_t value = 0;
  if (!image_.try_get(offset, &value)) [[unlikely]] return false;
  *out = value;
  return true;
}

bool AmdRadeonCombios::u16(uint32_t offset, uint16_t* out) const {
  ConstByteView bytes;
  if (!image_.try_subview(offset, 2, &bytes)) [[unlikely]] return false;
  *out = static_cast<uint16_t>(bytes[0] | bytes[1] << 8);
  return true;
}

bool AmdRadeonCombios::u32(uint32_t offset, uint32_t* out) const {
  ConstByteView bytes;
  if (!image_.try_subview(offset, 4, &bytes)) [[unlikely]] return false;
  *out = uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
  return true;
}

// A pointer word read at `base + offset`, checked to lead inside the image; 0 when it does not.
uint32_t AmdRadeonCombios::relative(uint32_t base, uint32_t offset) const {
  uint16_t pointer = 0;
  if (base == 0 || !u16(base + offset, &pointer)) return 0;
  return pointer < image_.size() ? pointer : 0;
}

uint32_t AmdRadeonCombios::table(CombiosTable which) const {
  if (!valid_) [[unlikely]] return 0;
  for (const CombiosPointer& pointer : kCombiosPointers) {
    if (pointer.table != which) continue;
    if (pointer.header_offset >= header_size_) return 0;   // section 1 step 4
    return relative(header_, pointer.header_offset);
  }
  uint8_t revision = 0;
  switch (which) {
    case CombiosTable::AsicInit3:
    case CombiosTable::AsicInit4:
    case CombiosTable::DetectedMem:
    case CombiosTable::AsicInit5: {
      const uint32_t misc = table(CombiosTable::MiscInfo);
      if (misc == 0 || !u8(misc, &revision) || revision == 0) return 0;
      if (which == CombiosTable::AsicInit5 && revision != 2) return 0;
      const uint32_t at = which == CombiosTable::AsicInit3 ? 3 : which == CombiosTable::AsicInit4 ? 5 : which == CombiosTable::DetectedMem ? 7 : 9;
      return relative(misc, at);
    }
    case CombiosTable::RamReset: {
      uint32_t at = table(CombiosTable::MemConfig);
      if (at == 0) return 0;
      uint8_t byte = 1;
      while (byte != 0) {   // bounded: every step reads one more byte of the image, and a read past the end stops it
        if (!u8(at, &byte)) [[unlikely]] return 0;
        ++at;
      }
      at += 2;
      return at < image_.size() ? at : 0;
    }
    case CombiosTable::Powerplay: return relative(table(CombiosTable::MobileInfo), 0x11);
    case CombiosTable::Gpio: return relative(table(CombiosTable::MobileInfo), 0x13);
    case CombiosTable::LcdDdcInfo: return relative(table(CombiosTable::MobileInfo), 0x15);
    case CombiosTable::TmdsPower: return relative(table(CombiosTable::MobileInfo), 0x17);
    case CombiosTable::TmdsPowerOn: return relative(table(CombiosTable::TmdsPower), 2);
    case CombiosTable::TmdsPowerOff: return relative(table(CombiosTable::TmdsPower), 4);
    default: return 0;
  }
}

// ---- Section 3

CombiosI2cBus AmdRadeonCombios::mm_engine_bus() {
  CombiosI2cBus bus;
  bus.kind = CombiosI2cBus::Kind::MmEngine;
  bus.id = kMmI2cBusId;
  return bus;
}

CombiosI2cBus AmdRadeonCombios::ddc_bus_of(const AmdRadeonChip& chip, DdcLine line, uint32_t clock_mask, uint32_t data_mask) {
  const bool rs300_class = chip.is(Family::RS300) || chip.is(Family::RS400) || chip.is(Family::RS480);
  switch (line) {
    case DdcLine::Monid:
      if (rs300_class) return gpio_set_bus(true, static_cast<uint8_t>(DdcLine::Monid), clock_mask, data_mask);
      if (chip.is(Family::R300) || chip.is(Family::R350)) return ddc_register_bus(kGpioDviDdc, static_cast<uint8_t>(DdcLine::Dvi));
      return ddc_register_bus(kGpioMonid, static_cast<uint8_t>(DdcLine::Monid));
    case DdcLine::Dvi: return ddc_register_bus(kGpioDviDdc, static_cast<uint8_t>(DdcLine::Dvi));
    case DdcLine::Vga: return ddc_register_bus(kGpioVgaDdc, static_cast<uint8_t>(DdcLine::Vga));
    case DdcLine::Crt2:
      if (chip.is(Family::R200) || chip.is(Family::R300) || chip.is(Family::R350)) {
        return ddc_register_bus(kGpioDviDdc, static_cast<uint8_t>(DdcLine::Crt2));
      }
      if (rs300_class || chip.at_least(Family::RV350)) return ddc_register_bus(kGpioMonid, static_cast<uint8_t>(DdcLine::Crt2));
      return ddc_register_bus(kGpioCrt2Ddc, static_cast<uint8_t>(DdcLine::Crt2));
    case DdcLine::Lcd: return gpio_set_bus(true, static_cast<uint8_t>(DdcLine::Lcd), clock_mask, data_mask);
    case DdcLine::Gpio: return gpio_set_bus(false, static_cast<uint8_t>(DdcLine::Gpio), clock_mask, data_mask);
    case DdcLine::None:
    default: return CombiosI2cBus{};
  }
}

CombiosI2cBus AmdRadeonCombios::i2c_info_bus() const {
  const uint32_t info = table(CombiosTable::I2cInfo);
  uint8_t blocks = 0;
  if (info == 0 || !u8(info + 2, &blocks)) return CombiosI2cBus{};
  for (uint32_t i = 0; i < blocks; ++i) {
    const uint32_t block = info + 3 + i * 5;
    uint8_t id = 0, clock = 0, data = 0;
    if (!u8(block, &id) || !u8(block + 3, &clock) || !u8(block + 4, &data)) [[unlikely]] return CombiosI2cBus{};
    if (id != kI2cInfoGpiopadBlock) continue;
    if (clock >= 32 || data >= 32) [[unlikely]] return CombiosI2cBus{};   // a bit number no 32-bit register has
    return gpio_set_bus(true, static_cast<uint8_t>(DdcLine::Lcd), 1u << clock, 1u << data);
  }
  return CombiosI2cBus{};
}

uint32_t AmdRadeonCombios::startup_buses(CombiosI2cBus (&out)[6]) const {
  uint32_t count = 0;
  out[count++] = ddc_bus(DdcLine::Dvi);
  out[count++] = ddc_bus(DdcLine::Vga);
  out[count++] = mm_engine_bus();
  if (chip_.is(Family::R300) || chip_.is(Family::R350)) return count;
  if (chip_.is(Family::RS300) || chip_.is(Family::RS400) || chip_.is(Family::RS480)) {
    out[count++] = ddc_bus(DdcLine::Crt2);   // "monid": DDC number 4 is GPIO_MONID on these chips
    const CombiosI2cBus gpiopad = i2c_info_bus();
    if (gpiopad.valid()) out[count++] = gpiopad;
    return count;
  }
  out[count++] = ddc_bus(DdcLine::Monid);
  if (!chip_.is(Family::R200) && chip_.before(Family::R300)) out[count++] = ddc_bus(DdcLine::Crt2);
  return count;
}

// ---- Section 4

CombiosStatus AmdRadeonCombios::clock_info(CombiosClockInfo* out) const {
  const uint32_t pll = table(CombiosTable::PllInfo);
  if (pll == 0) return CombiosStatus::Absent;
  uint8_t revision = 0;
  uint16_t mclk = 0, sclk = 0, p_ref = 0, p_div = 0, s_ref = 0, s_div = 0, m_ref = 0, m_div = 0;
  uint32_t p_min = 0, p_max = 0, s_min = 0, s_max = 0, m_min = 0, m_max = 0;
  bool ok = u8(pll, &revision) && u16(pll + 0x08, &mclk) && u16(pll + 0x0a, &sclk) && u16(pll + 0x0e, &p_ref) && u16(pll + 0x10, &p_div) &&
            u32(pll + 0x12, &p_min) && u32(pll + 0x16, &p_max) && u16(pll + 0x1a, &s_ref) && u16(pll + 0x1c, &s_div) &&
            u32(pll + 0x1e, &s_min) && u32(pll + 0x22, &s_max) && u16(pll + 0x26, &m_ref) && u16(pll + 0x28, &m_div) &&
            u32(pll + 0x2a, &m_min) && u32(pll + 0x2e, &m_max);
  // Input ranges: from the table for later revisions, else 40 to 500 (0.4 to 5 MHz).
  uint32_t p_in_min = 40, p_in_max = 500, s_in_min = 40, s_in_max = 500, m_in_min = 40, m_in_max = 500;
  if (ok && revision > 9) ok = u32(pll + 0x36, &p_in_min) && u32(pll + 0x3a, &p_in_max);
  if (ok && revision > 10) {
    ok = u32(pll + 0x48, &s_in_min) && u32(pll + 0x4c, &s_in_max) && u32(pll + 0x5a, &m_in_min) && u32(pll + 0x5e, &m_in_max);
  }
  if (!ok) [[unlikely]] return CombiosStatus::Truncated;

  CombiosClockInfo info;
  info.p1pll.reference_freq = p_ref;
  info.p1pll.reference_div = p_div;
  info.p1pll.pll_out_min = p_min;
  info.p1pll.pll_out_max = p_max;
  info.p1pll.pll_in_min = p_in_min;
  info.p1pll.pll_in_max = p_in_max;
  info.p2pll = info.p1pll;
  apply_divider_ranges(PllKind::P1Legacy, &info.p1pll);
  apply_divider_ranges(PllKind::P2Legacy, &info.p2pll);
  info.spll.reference_freq = s_ref;
  info.spll.reference_div = s_div;
  info.spll.pll_out_min = s_min;
  info.spll.pll_out_max = s_max;
  info.spll.pll_in_min = s_in_min;
  info.spll.pll_in_max = s_in_max;
  apply_divider_ranges(PllKind::EngineMemory, &info.spll);
  info.mpll.reference_freq = m_ref;
  info.mpll.reference_div = m_div;
  info.mpll.pll_out_min = m_min;
  info.mpll.pll_out_max = m_max;
  info.mpll.pll_in_min = m_in_min;
  info.mpll.pll_in_max = m_in_max;
  apply_divider_ranges(PllKind::EngineMemory, &info.mpll);
  info.default_mclk = mclk != 0 ? mclk : 20000;
  info.default_sclk = sclk != 0 ? sclk : 20000;
  info.max_pixel_clock = p_max != 0 ? p_max : 35000;
  *out = info;
  return CombiosStatus::Ok;
}

bool AmdRadeonCombios::sideport_memory() const {
  if (!chip_.igp() || chip_.is(Family::RS400)) return false;
  const uint32_t info = table(CombiosTable::IntegratedSystemInfo);
  uint16_t word = 0;
  return info != 0 && u16(info + 4, &word) && word != 0;
}

// ---- Section 5

uint32_t AmdRadeonCombios::primary_dac_adjust() const {
  const bool rs300_class = chip_.is(Family::RS300) || chip_.is(Family::RS400) || chip_.is(Family::RS480);
  const uint32_t fallback = rs300_class ? 0 : 0x808;
  const bool forced = (chip_.device_id() == 0x5159 && chip_.subsystem_vendor() == 0x174b && chip_.subsystem_device() == 0x7c28) ||
                      (chip_.device_id() == 0x514d && chip_.subsystem_vendor() == 0x174b && chip_.subsystem_device() == 0x7149);
  const uint32_t crt = table(CombiosTable::CrtInfo);
  if (forced || crt == 0) return fallback;
  uint8_t revision = 0, b2 = 0, b3 = 0;
  if (!u8(crt, &revision) || !u8(crt + 2, &b2)) [[unlikely]] return fallback;
  uint32_t bandgap = b2 & 0xfu, dac = 0;
  if ((revision & 3) < 2) {
    dac = (b2 >> 4) & 0xfu;
  } else {
    if (!u8(crt + 3, &b3)) [[unlikely]] return fallback;
    dac = b3 & 0xfu;
  }
  if (bandgap == 0 || dac == 0) return fallback;
  return bandgap << 8 | dac;
}

CombiosStatus AmdRadeonCombios::tv_standard(TvStandard* standard, uint32_t* reference_clock) const {
  const uint32_t tv = table(CombiosTable::TvInfo);
  if (tv == 0) return CombiosStatus::Absent;
  uint8_t marker = 0, b7 = 0, b9 = 0;
  if (!u8(tv + 6, &marker) || !u8(tv + 7, &b7) || !u8(tv + 9, &b9)) [[unlikely]] return CombiosStatus::Truncated;
  if (marker != 'T') return CombiosStatus::Invalid;
  static constexpr TvStandard kStandards[16] = {
      TvStandard::Ntsc, TvStandard::Ntsc,  TvStandard::Pal,  TvStandard::PalM, TvStandard::Pal60, TvStandard::NtscJ,
      TvStandard::ScartPal, TvStandard::Ntsc, TvStandard::Ntsc, TvStandard::Ntsc, TvStandard::Ntsc, TvStandard::Ntsc,
      TvStandard::Ntsc, TvStandard::Ntsc,  TvStandard::Ntsc, TvStandard::Ntsc};
  *standard = kStandards[b7 & 0xf];
  if (reference_clock != nullptr) *reference_clock = (b9 >> 2) & 3u;
  return CombiosStatus::Ok;
}

TvDacAdjust AmdRadeonCombios::default_tv_dac_adjust(const AmdRadeonChip& chip) {
  uint32_t value = 0;
  switch (chip.family()) {
    case Family::RV100: value = 0x280000; break;
    case Family::RV200: value = 0x880000; break;
    case Family::RV250: value = chip.mobility() ? 0x880000 : 0x770000; break;
    case Family::RS300: value = 0x290000; break;
    case Family::RV280: value = 0x560000; break;
    case Family::R300:
    case Family::RV350:
    case Family::RV380:
    case Family::RS400:
    case Family::RS480: value = 0x780000; break;
    case Family::R350: value = 0x770000; break;
    case Family::R420:
    case Family::R423:
    case Family::RV410: value = 0x1080000; break;
    default: value = 0; break;   // R100, RS100, RS200, R200 (and chips without a legacy TV DAC)
  }
  return TvDacAdjust{value, value, value};
}

TvDacAdjust AmdRadeonCombios::tv_dac_adjust() const {
  const auto pack = [](uint32_t bandgap, uint32_t dac) { return (bandgap & 0xfu) << 16 | (dac & 0xfu) << 20; };
  const uint32_t tv = table(CombiosTable::TvInfo);
  uint8_t revision = 0;
  if (tv != 0 && u8(tv + 3, &revision) && revision > 1) {
    uint8_t b[6] = {};
    bool ok = true;
    const uint32_t bytes = revision > 4 ? 6 : 3;
    for (uint32_t i = 0; i < bytes; ++i) ok = ok && u8(tv + 0xc + i, &b[i]);
    if (ok) {
      TvDacAdjust adjust;
      if (revision > 4) {
        adjust = {pack(b[0], b[1]), pack(b[2], b[3]), pack(b[4], b[5])};
      } else {
        adjust = {pack(b[0], b[0] >> 4), pack(b[1], b[1] >> 4), pack(b[2], b[2] >> 4)};
      }
      if (adjust.ps2 != 0) return adjust;   // all-zero PS/2 value: the table is not used (status file, open gaps)
    }
  }
  const uint32_t crt = table(CombiosTable::CrtInfo);
  if (crt != 0 && u8(crt, &revision)) {
    uint8_t b3 = 0, b4 = 0, b5 = 0;
    uint32_t value = 0;
    bool ok = false;
    if ((revision & 3) < 2) {
      ok = u8(crt + 3, &b3);
      value = pack(b3, b3 >> 4);
    } else {
      ok = u8(crt + 4, &b4) && u8(crt + 5, &b5);
      value = pack(b4, b5);
    }
    if (ok && value != 0) return TvDacAdjust{value, value, value};
  }
  return default_tv_dac_adjust(chip_);
}

CombiosStatus AmdRadeonCombios::panel(CombiosPanel* out) const {
  const uint32_t lcd = table(CombiosTable::LcdInfo);
  if (lcd == 0) return CombiosStatus::Absent;
  CombiosPanel panel;
  uint16_t width = 0, height = 0, vcc = 0, ref = 0, fb = 0;
  uint8_t power = 0, post = 0, delays = 0;
  uint32_t flags = 0;
  bool ok = u16(lcd + 0x19, &width) && u16(lcd + 0x1b, &height) && u8(lcd + 0x24, &power) && u16(lcd + 0x2c, &vcc) &&
            u16(lcd + 0x2e, &ref) && u8(lcd + 0x30, &post) && u16(lcd + 0x31, &fb) && u8(lcd + 0x38, &delays) && u32(lcd + 0x39, &flags);
  for (uint32_t i = 0; ok && i < 24; ++i) {
    uint8_t c = 0;
    ok = u8(lcd + 1 + i, &c);
    panel.name[i] = static_cast<char>(c);
  }
  if (!ok) [[unlikely]] return CombiosStatus::Truncated;
  panel.name[24] = 0;
  panel.width = width;
  panel.height = height;
  panel.power_delay_ms = power;
  panel.vcc_delay_ms = vcc < kPanelVccDelayMax ? vcc : kPanelVccDelayMax;
  panel.ref_divider = ref;
  panel.post_divider = post;
  panel.fb_divider = fb;
  panel.use_bios_dividers = ref != 0 && fb > 3;
  panel.digon_delay = delays & 0xfu;
  panel.blon_delay = (delays >> 4) & 0xfu;

  uint32_t gen = kLvdsFullBacklight;
  gen |= (flags & 0x1) != 0 ? kLvdsPanelFormat : 0;
  gen |= (flags & 0x10) != 0 ? kLvdsPanelType : 0;
  const uint32_t modulation = (flags >> 8) & 0x7;
  gen |= modulation == 1 ? kLvds2Grey : modulation == 2 ? kLvds4Grey : 0;
  gen |= (flags & 0x10000) != 0 ? kLvdsFpPolLow : 0;
  gen |= (flags & 0x20000) != 0 ? kLvdsLpPolLow : 0;
  gen |= (flags & 0x40000) != 0 ? kLvdsDtmPolLow : 0;
  gen |= (flags & 0x800000) != 0 ? kLvdsBlClkSel : 0;
  gen |= flags & kLvdsHsyncDelayMask;
  panel.lvds_gen_cntl = gen;

  for (uint32_t i = 0; i < kPanelTimingRecords; ++i) {
    uint16_t record = 0;
    if (!u16(lcd + 0x40 + i * 2, &record)) [[unlikely]] return CombiosStatus::Truncated;
    if (record == 0) break;
    uint16_t w0 = 0, w2 = 0;
    if (!u16(record, &w0) || !u16(record + 2, &w2)) [[unlikely]] return CombiosStatus::Truncated;
    if (w0 != width || w2 != height) continue;
    uint16_t w9 = 0, w17 = 0, w19 = 0, w21 = 0, w24 = 0, w26 = 0, w28 = 0;
    uint8_t b23 = 0;
    if (!(u16(record + 9, &w9) && u16(record + 17, &w17) && u16(record + 19, &w19) && u16(record + 21, &w21) && u8(record + 23, &b23) &&
          u16(record + 24, &w24) && u16(record + 26, &w26) && u16(record + 28, &w28))) [[unlikely]] {
      return CombiosStatus::Truncated;
    }
    // Unsigned arithmetic, as the companion describes: a negative difference wraps (and an hsync offset beyond the width becomes 72).
    PanelMode& mode = panel.mode;
    mode.hdisplay = width;
    mode.vdisplay = height;
    mode.htotal = width + (uint32_t{w17} - w19) * 8;
    uint32_t hsync = (uint32_t{w21} - w19 - 1) * 8;
    hsync = hsync > width ? 72 : hsync;
    mode.hsync_start = width + hsync;
    mode.hsync_end = mode.hsync_start + uint32_t{b23} * 8;
    mode.vtotal = height + (uint32_t{w24} - w26);
    mode.vsync_start = height + ((uint32_t{w28} & 0x7ff) - w26);
    mode.vsync_end = mode.vsync_start + ((uint32_t{w28} & 0xf800) >> 11);
    mode.clock = w9;
    panel.has_mode = true;
    break;
  }
  *out = panel;
  return CombiosStatus::Ok;
}

void AmdRadeonCombios::panel_from_registers(AmdRadeonRegisterAccess& access, CombiosPanel* out) {
  CombiosPanel panel;
  panel.from_registers = true;
  const uint32_t ss = access.read(lr::kRadeonLvdsSsGenCntl);
  const uint32_t vert = access.read(lr::kRadeonFpVertStretch);
  const uint32_t horz = access.read(lr::kRadeonFpHorzStretch);
  panel.power_delay_ms = 200;
  panel.lvds_gen_cntl = access.read(lr::kRadeonLvdsGenCntl);
  panel.digon_delay = (ss >> 16) & 0xfu;
  panel.blon_delay = (ss >> 20) & 0xfu;
  panel.height = (vert & lr::kRadeonVertStretchEnable) != 0 ? ((vert & lr::kRadeonVertPanelSize) >> 12) + 1
                                                             : (access.read(lr::kRadeonCrtcVTotalDisp) >> 16) + 1;
  panel.width = (horz & lr::kRadeonHorzStretchEnable) != 0 ? (((horz & lr::kRadeonHorzPanelSize) >> 16) + 1) * 8
                                                            : (((access.read(lr::kRadeonCrtcHTotalDisp) >> 16) & 0x1ff) + 1) * 8;
  if (panel.width < 640 || panel.height < 480) {
    panel.width = 640;
    panel.height = 480;
  }
  const uint32_t select = (access.read(AmdRadeonRegisterAccess::kClockCntlIndex) >> 8) & 3;
  const uint32_t divider = access.pll_read(lr::kRadeonPpllDiv0 + select);
  if ((divider & kPanelFirmwareDefaultMask) != kPanelFirmwareDefaultDiv) {
    panel.ref_divider = access.pll_read(lr::kRadeonPpllRefDiv) & lr::kRadeonPpllRefDivMask;
    panel.post_divider = kLegacyPostDividers[(divider >> 16) & 7];
    panel.fb_divider = divider & 0x7ff;
    panel.use_bios_dividers = panel.ref_divider != 0 && panel.fb_divider > 3;
  }
  panel.vcc_delay_ms = 200;
  *out = panel;
}

CombiosStatus AmdRadeonCombios::panel_ddc(CombiosI2cBus* out) const {
  const uint32_t ddc = table(CombiosTable::LcdDdcInfo);
  if (ddc == 0) return CombiosStatus::Absent;
  uint8_t line = 0;
  if (!u8(ddc + 2, &line)) [[unlikely]] return CombiosStatus::Truncated;
  if (line > static_cast<uint8_t>(DdcLine::Gpio)) [[unlikely]] return CombiosStatus::Invalid;
  uint32_t clock = 0, data = 0;
  const DdcLine which = static_cast<DdcLine>(line);
  if (which == DdcLine::Lcd || which == DdcLine::Gpio) {
    if (!u32(ddc + 3, &clock) || !u32(ddc + 7, &data)) [[unlikely]] return CombiosStatus::Truncated;
  }
  *out = ddc_bus(which, clock, data);
  return CombiosStatus::Ok;
}

TmdsPllTable AmdRadeonCombios::default_tmds_pll_table(const AmdRadeonChip& chip) {
  constexpr uint32_t kAny = 0xffffffffu;
  TmdsPllTable t;
  switch (chip.family()) {
    case Family::R100:
    case Family::RV100:
    case Family::RS200: t.entries[0] = {12000, 0xa1b}, t.entries[1] = {kAny, 0xa3f}; break;
    case Family::RV200:
    case Family::R200: t.entries[0] = {15000, 0xa1b}, t.entries[1] = {kAny, 0xa3f}; break;
    case Family::RV250: t.entries[0] = {15500, 0x81b}, t.entries[1] = {kAny, 0x83f}; break;
    case Family::RV280: t.entries[0] = {13000, 0x400f4}, t.entries[1] = {15000, 0x400f7}, t.entries[2] = {kAny, 0x40111}; break;
    case Family::R300:
    case Family::R350:
    case Family::R420:
    case Family::R423:
    case Family::RV410: t.entries[0] = {kAny, 0xb01cb}; break;
    case Family::RV350:
    case Family::RV380: t.entries[0] = {15000, 0xb0155}, t.entries[1] = {kAny, 0xb01cb}; break;
    default: break;   // RS100, RS300, RS400, RS480: none
  }
  return t;
}

TmdsPllTable AmdRadeonCombios::tmds_pll_table(bool* from_bios) const {
  if (from_bios != nullptr) *from_bios = false;
  const uint32_t dfp = table(CombiosTable::DfpInfo);
  uint8_t revision = 0, count = 0;
  if (dfp == 0 || !u8(dfp, &revision) || (revision != 3 && revision != 4) || !u8(dfp + 5, &count)) return default_tmds_pll_table(chip_);
  const uint32_t entries = count + 1u < 4 ? count + 1u : 4;
  TmdsPllTable t;
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t step = revision == 3 ? 10 * i : i == 0 ? 0 : 10 + 6 * (i - 1);
    uint32_t value = 0;
    uint16_t freq = 0;
    if (!u32(dfp + 0x08 + step, &value) || !u16(dfp + 0x10 + step, &freq)) [[unlikely]] return default_tmds_pll_table(chip_);
    t.entries[i] = {freq, value};
  }
  if (from_bios != nullptr) *from_bios = true;
  return t;
}

// ---- Section 6

ExternalTmds AmdRadeonCombios::external_tmds(bool powerpc_mac) const {
  ExternalTmds tmds;
  constexpr uint8_t kSil164 = 0x38;
  if (chip_.igp()) {
    tmds.present = true;
    tmds.slave = kSil164;
    tmds.bus = ddc_bus(DdcLine::Monid);
    return tmds;
  }
  const uint32_t info = table(CombiosTable::ExtTmdsInfo);
  uint8_t revision = 0, slave = 0, line = 0, b9 = 0;
  if (info != 0 && u8(info, &revision) && u8(info + 6, &slave) && u8(info + 7, &line) && u8(info + 9, &b9) &&
      line <= static_cast<uint8_t>(DdcLine::Gpio)) {
    tmds.present = true;
    tmds.slave = slave >> 1;
    tmds.bus = line == static_cast<uint8_t>(DdcLine::Lcd) ? mm_engine_bus() : ddc_bus(static_cast<DdcLine>(line));
    tmds.dual_link = revision >= 3 || (b9 & 1) != 0;
    return tmds;
  }
  if (info == 0 && powerpc_mac) {
    tmds.present = true;
    tmds.slave = kSil164;
    tmds.bus = ddc_bus(DdcLine::Monid);
  }
  return tmds;
}

// ---- Section 9

bool AmdRadeonCombios::connector_from_word(uint32_t index, uint16_t word, CombiosConnector* out) const {
  const uint32_t type = word >> 12;
  const uint32_t line = (word >> 8) & 0xf;
  bool external = (word & 0x10) != 0;
  const bool tv_dac = (word & 0x1) != 0;
  const uint16_t device = chip_.device_id(), vendor = chip_.subsystem_vendor(), sub = chip_.subsystem_device();
  // The per-board corrections.
  if (device == 0x515e && vendor == 0x1014 && type == 2 && line == static_cast<uint32_t>(DdcLine::Crt2)) return false;
  if (device == 0x5b60 && vendor == 0x17af && sub == 0x201e && type == 3 && index == 2) return false;
  if (device == 0x5159 && vendor == 0x1014 && sub == 0x029a) external = false;

  CombiosConnector c;
  c.id = static_cast<uint8_t>(index);
  const uint32_t analog = tv_dac ? device::kCrt2 : device::kCrt1;
  const uint32_t digital = external ? device::kDfp2 : device::kDfp1;
  const bool dual = external && !chip_.igp() && external_tmds().dual_link;
  switch (type) {
    case 1: c.kind = ConnectorKind::DviD, c.devices = digital, c.object = ConnectorObject::SingleLinkDviD; break;
    case 2: c.kind = ConnectorKind::Vga, c.devices = analog, c.object = ConnectorObject::Vga; break;
    case 3:
      c.kind = ConnectorKind::DviI, c.devices = analog | digital;
      c.object = dual ? ConnectorObject::DualLinkDviI : ConnectorObject::SingleLinkDviI;
      break;
    case 4:
      c.kind = ConnectorKind::DviD, c.devices = digital;
      c.object = !external ? ConnectorObject::SingleLinkDviI : dual ? ConnectorObject::DualLinkDviD : ConnectorObject::SingleLinkDviD;
      break;
    case 5: c.kind = ConnectorKind::Composite, c.devices = device::kTv1, c.object = ConnectorObject::SVideo; break;
    case 6: c.kind = ConnectorKind::SVideo, c.devices = device::kTv1, c.object = ConnectorObject::SVideo; break;
    default: return false;   // 0 none, 7 unsupported, 8 to 15 undefined
  }
  if (type == 1 || type == 3 || type == 4) c.hpd = external ? HpdPin::Hpd2 : HpdPin::Hpd1;
  if (type <= 4) {
    c.ddc = line == static_cast<uint32_t>(DdcLine::Lcd) ? i2c_info_bus()
            : line <= static_cast<uint32_t>(DdcLine::Gpio) ? ddc_bus(static_cast<DdcLine>(line))
                                                           : CombiosI2cBus{};
  }
  *out = c;
  return true;
}

void AmdRadeonCombios::add_lvds_and_tv(CombiosConnectors* out) const {
  if ((chip_.mobility() || chip_.igp()) && table(CombiosTable::LcdInfo) != 0) {
    CombiosConnector lvds;
    lvds.id = 5;
    lvds.kind = ConnectorKind::Lvds;
    lvds.object = ConnectorObject::Lvds;
    lvds.devices = device::kLcd1;
    CombiosI2cBus bus;
    if (panel_ddc(&bus) == CombiosStatus::Ok) lvds.ddc = bus;
    (void)out->add(lvds);
  }
  if (r100_or_r200(chip_)) return;
  TvStandard standard = TvStandard::Ntsc;
  if (tv_standard(&standard, nullptr) != CombiosStatus::Ok) return;
  const uint16_t device = chip_.device_id(), vendor = chip_.subsystem_vendor(), sub = chip_.subsystem_device();
  if ((device == 0x5975 && vendor == 0x1025 && sub == 0x009f) || (device == 0x5974 && vendor == 0x103c && sub == 0x280a) ||
      (device == 0x5955 && vendor == 0x1462 && sub == 0x0131)) {
    return;   // boards without a TV port
  }
  CombiosConnector tv;
  tv.id = 6;
  tv.kind = ConnectorKind::SVideo;
  tv.object = ConnectorObject::SVideo;
  tv.devices = device::kTv1;
  (void)out->add(tv);
}

bool AmdRadeonCombios::connectors(CombiosConnectors* out) const {
  CombiosConnectors list;
  const uint32_t info = table(CombiosTable::ConnectorInfo);
  if (info != 0) {
    for (uint32_t i = 0; i < 4; ++i) {
      uint16_t word = 0;
      if (!u16(info + 2 + i * 2, &word) || word == 0) break;
      CombiosConnector c;
      if (connector_from_word(i, word, &c)) (void)list.add(c);
    }
  } else if (table(CombiosTable::DfpInfo) != 0) {
    CombiosConnector c;
    c.kind = ConnectorKind::DviI;
    c.object = ConnectorObject::SingleLinkDviI;
    c.devices = device::kCrt1 | device::kDfp1;
    c.hpd = HpdPin::Hpd1;
    c.ddc = ddc_bus(DdcLine::Dvi);
    (void)list.add(c);
  } else if (table(CombiosTable::CrtInfo) != 0) {
    CombiosConnector c;
    c.kind = ConnectorKind::Vga;
    c.object = ConnectorObject::Vga;
    c.devices = device::kCrt1;
    c.ddc = ddc_bus(DdcLine::Vga);
    (void)list.add(c);
  } else {
    return false;
  }
  add_lvds_and_tv(&list);
  *out = list;
  return true;
}

BoardTable AmdRadeonCombios::choose_board_table(const AmdRadeonChip& chip, const BoardIdentity& identity) {
  const char* m = identity.machine;
  const uint16_t device = chip.device_id(), vendor = chip.subsystem_vendor(), sub = chip.subsystem_device();
  if (identity.powerpc_mac) {
    if (equal(m, "PowerBook3,3")) return BoardTable::PowerbookVga;
    if (equal(m, "PowerBook3,4") || equal(m, "PowerBook3,5")) return BoardTable::PowerbookInternal;
    if (starts_with(m, "PowerBook5,") && m[11] >= '1' && m[11] <= '9' && m[12] == 0) return BoardTable::PowerbookExternal;
    if (equal(m, "PowerBook4,1") || equal(m, "PowerBook4,2") || equal(m, "PowerBook4,3") || equal(m, "PowerBook6,3") ||
        equal(m, "PowerBook6,5") || equal(m, "PowerBook6,7")) {
      return BoardTable::Ibook;
    }
    if (equal(m, "PowerMac3,5")) return BoardTable::MacG4Silver;
    if (equal(m, "PowerMac4,4")) return BoardTable::Emac;
    if (equal(m, "PowerMac10,1")) return BoardTable::MiniInternal;
    if (equal(m, "PowerMac10,2")) return BoardTable::MiniExternal;
    if (equal(m, "PowerMac12,1")) return BoardTable::ImacG5Isight;
    if (device == 0x4a48 && vendor == 0x1002 && sub == 0x4a48) return BoardTable::MacX800;
    if ((equal(m, "PowerMac7,2") || equal(m, "PowerMac7,3")) && device == 0x4150 && vendor == 0x1002 && sub == 0x4150) {
      return BoardTable::MacG59600;
    }
    if (device == 0x4c66 && vendor == 0x1002 && sub == 0x4c66) return BoardTable::Sam440ep;
  }
  if (identity.powerpc64 && chip.rn50()) return BoardTable::Rn50Power;
  if (starts_with(identity.of_node_name, "SUNW,XVR-300")) return BoardTable::SunXvr300;
  return BoardTable::Generic;
}

bool AmdRadeonCombios::mac_laptop_board(BoardTable table) {
  return table == BoardTable::Ibook || table == BoardTable::PowerbookExternal || table == BoardTable::PowerbookInternal ||
         table == BoardTable::PowerbookVga;
}

void AmdRadeonCombios::builtin_connectors(const AmdRadeonChip& chip, BoardTable table, CombiosConnectors* out) {
  CombiosConnectors list;
  if (table == BoardTable::Generic || table == BoardTable::None) {
    CombiosConnector c;
    uint8_t id = 0;
    if (chip.has(flag::kSingleCrtc)) {
      c.id = id++, c.kind = ConnectorKind::Vga, c.object = ConnectorObject::Vga, c.devices = device::kCrt1;
      c.ddc = ddc_bus_of(chip, DdcLine::Vga);
      (void)list.add(c);
    } else if (chip.mobility()) {
      c.id = id++, c.kind = ConnectorKind::Lvds, c.object = ConnectorObject::Lvds, c.devices = device::kLcd1;
      (void)list.add(c);
      c = CombiosConnector{};
      c.id = id++, c.kind = ConnectorKind::Vga, c.object = ConnectorObject::Vga, c.devices = device::kCrt1;
      c.ddc = ddc_bus_of(chip, DdcLine::Vga);
      (void)list.add(c);
    } else {
      c.id = id++, c.kind = ConnectorKind::DviI, c.object = ConnectorObject::SingleLinkDviI;
      c.devices = device::kCrt2 | device::kDfp1, c.hpd = HpdPin::Hpd1;
      c.ddc = ddc_bus_of(chip, DdcLine::Dvi);
      (void)list.add(c);
      c = CombiosConnector{};
      c.id = id++, c.kind = ConnectorKind::Vga, c.object = ConnectorObject::Vga, c.devices = device::kCrt1;
      c.ddc = ddc_bus_of(chip, DdcLine::Vga);
      (void)list.add(c);
    }
    if (!r100_or_r200(chip)) {
      c = CombiosConnector{};
      c.id = id, c.kind = ConnectorKind::SVideo, c.object = ConnectorObject::SVideo, c.devices = device::kTv1;
      (void)list.add(c);
    }
    *out = list;
    return;
  }
  for (const BuiltinConnector& row : kBuiltinConnectors) {
    if (row.board != table) continue;
    CombiosConnector c;
    c.id = row.id;
    c.kind = row.kind;
    c.object = row.object;
    c.devices = row.devices;
    c.hpd = row.hpd;
    c.ddc = ddc_bus_of(chip, row.ddc);
    (void)list.add(c);
  }
  *out = list;
}

// ---- Sections 10 to 12

CombiosStatus AmdRadeonCombios::power_state(CombiosPowerState* out) const {
  const uint32_t pp = table(CombiosTable::Powerplay);
  if (pp == 0) return CombiosStatus::Absent;
  uint8_t revision = 0;
  uint16_t misc = 0;
  uint32_t mclk = 0, sclk = 0;
  if (!u8(pp, &revision) || !u16(pp + 5, &misc) || !u32(pp + 7, &mclk) || !u32(pp + 0x0b, &sclk)) [[unlikely]] {
    return CombiosStatus::Truncated;
  }
  CombiosPowerState state;
  state.mclk = mclk;
  state.sclk = sclk;
  state.voltage_gpio = (misc & 0x4) != 0;
  state.gpio_active_high = (misc & 0x8) != 0;
  if (state.voltage_gpio) {
    uint16_t reg = 0;
    uint8_t bit = 0;
    if (revision < 6) {
      if (!u16(pp + 0x10, &reg) || !u8(pp + 0x12, &bit)) [[unlikely]] return CombiosStatus::Truncated;
    } else {
      uint16_t record = 0;
      if (!u16(pp + 0x11, &record) || record == 0 || !u16(record, &reg) || !u8(record + 2, &bit)) [[unlikely]] {
        return CombiosStatus::Truncated;
      }
    }
    if (bit >= 32) [[unlikely]] return CombiosStatus::Invalid;
    state.gpio_reg = uint32_t{reg} * 4;
    state.gpio_bit = bit;
  }
  if (revision > 4) {
    uint16_t misc2 = 0;
    if (!u16(pp + 0x13, &misc2)) [[unlikely]] return CombiosStatus::Truncated;
    const uint32_t delay = (misc2 >> 8) & 7;
    state.voltage_delay_us = delay <= 4 ? delay * 33 : 0;
  }
  if (revision > 6) {
    uint8_t lanes = 0;
    if (!u8(pp + 0x15, &lanes)) [[unlikely]] return CombiosStatus::Truncated;
    state.pcie_lanes = lanes;
  }
  *out = state;
  return CombiosStatus::Ok;
}

CombiosStatus AmdRadeonCombios::thermal(CombiosThermal* out) const {
  const uint32_t od = table(CombiosTable::OverdriveInfo);
  if (od == 0) {
    if (chip_.device_id() == 0x4152 && chip_.subsystem_vendor() == 0x1043 && chip_.subsystem_device() == 0xc002) {
      CombiosThermal t;
      t.controller = ThermalController::F75375;
      t.address = 0x28;
      t.bus = ddc_bus(DdcLine::Monid);
      *out = t;
      return CombiosStatus::Ok;
    }
    return CombiosStatus::Absent;
  }
  uint8_t revision = 0, controller = 0, line = 0, address = 0;
  if (!u8(od, &revision)) [[unlikely]] return CombiosStatus::Truncated;
  const uint32_t at = revision == 0 ? 3 : 4;
  if (!u8(od + at, &controller) || !u8(od + at + 1, &line) || !u8(od + at + 2, &address)) [[unlikely]] return CombiosStatus::Truncated;
  line &= 0x3f;
  CombiosThermal t;
  t.controller = controller == 1 ? ThermalController::Lm63 : controller == 2 ? ThermalController::Adm1032 : ThermalController::None;
  t.address = address >> 1;
  if (line == static_cast<uint8_t>(DdcLine::Lcd)) {
    t.bus = mm_engine_bus();
  } else if (line == static_cast<uint8_t>(DdcLine::Gpio) && revision >= 2) {
    uint8_t clock = 0, data = 0;
    if (!u8(od + 0xa, &clock) || !u8(od + 0xb, &data)) [[unlikely]] return CombiosStatus::Truncated;
    if (clock >= 32 || data >= 32) [[unlikely]] return CombiosStatus::Invalid;
    t.bus = ddc_bus(DdcLine::Gpio, 1u << clock, 1u << data);
  } else if (line <= static_cast<uint8_t>(DdcLine::Gpio)) {
    t.bus = ddc_bus(static_cast<DdcLine>(line));
  } else {
    return CombiosStatus::Invalid;
  }
  *out = t;
  return CombiosStatus::Ok;
}

bool AmdRadeonCombios::edid_valid(ConstByteView edid) {
  if (edid.size() < kEdidBlock || edid.size() % kEdidBlock != 0) [[unlikely]] return false;
  if (!edid.first(8).equals(ConstByteView(kEdidHeader, 8))) [[unlikely]] return false;
  for (uint64_t block = 0; block < edid.size(); block += kEdidBlock) {
    uint32_t sum = 0;
    for (const uint8_t byte : edid.subview(block, kEdidBlock)) sum += byte;
    if ((sum & 0xff) != 0) [[unlikely]] return false;
  }
  return true;
}

CombiosStatus AmdRadeonCombios::hardcoded_edid(ConstByteView* out) const {
  const uint32_t edid = table(CombiosTable::HardcodedEdid);
  if (edid == 0) return CombiosStatus::Absent;
  uint8_t extensions = 0;
  if (!u8(edid + 0x7e, &extensions)) [[unlikely]] return CombiosStatus::Truncated;
  ConstByteView block;
  if (!image_.try_subview(edid, kEdidBlock * (uint32_t{extensions} + 1), &block)) [[unlikely]] return CombiosStatus::Truncated;
  if (!edid_valid(block)) [[unlikely]] return CombiosStatus::Invalid;
  *out = block;
  return CombiosStatus::Ok;
}

}  // namespace hardware::amd_radeon
