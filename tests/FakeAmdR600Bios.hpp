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

// A made-up R600/R700 video BIOS for the display tests (docs/Hardware/AMD/R600R700.md 12; AtomBios.md 12.2 to 12.4, 12.11): an
// Object_Header with a DVI-I (DAC and TMDS paths), a VGA, an HDMI on UNIPHY link B, a DisplayPort and an S-Video connector, the
// GPIO_I2C_Info lines of DDC1 to DDC3, the GPIO_Pin_LUT HPD pins, and a FirmwareInfo 1.4 with the pixel PLL limits. Offsets come from
// the public ATOM structure layouts as AtomBios.md gives them. Options: a DDC/clock-data router (a GPIO expander at 0x20 on a fourth
// line, DDC4) in front of the HDMI connector, and a Nutmeg DP-to-VGA bridge behind the LVTMA in place of the VGA's DAC.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

namespace amdr600test {

using amdatomtest::hi;
using amdatomtest::lo;

// A table built by offsets from its own start (header included); body() is what ImageBuilder::data wants.
struct TableBytes {
  std::vector<uint8_t> t;
  explicit TableBytes(uint32_t size) : t(size, 0) {}
  void u8(uint32_t at, uint8_t v) { t.at(at) = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, lo(v)); u8(at + 1, hi(v)); }
  void u32(uint32_t at, uint32_t v) { u16(at, static_cast<uint16_t>(v)); u16(at + 2, static_cast<uint16_t>(v >> 16)); }
  std::vector<uint8_t> body() const { return std::vector<uint8_t>(t.begin() + 4, t.end()); }
};

// Object ids: type << 12 | enum << 8 | id.
constexpr uint16_t kConnDviI = 0x3101, kConnVga = 0x3105, kConnHdmi = 0x310C, kConnDp = 0x3113, kConnSvideo = 0x3107;
constexpr uint16_t kEncDac1 = 0x2115, kEncTmds1 = 0x2113, kEncDac2 = 0x2116, kEncUniphyB = 0x221E, kEncUniphy1 = 0x2120, kEncTv = 0x2118;
constexpr uint16_t kGpu = 0x1100;
constexpr uint16_t kEncLvtma = 0x211F, kEncNutmeg = 0x2122, kRouter = 0x4101;
constexpr uint8_t kRouterAddress = 0x20;   // 7-bit
constexpr uint8_t kRouterDdcPins = 0x03, kRouterDdcState = 0x01, kRouterCdPins = 0x0C, kRouterCdState = 0x04;
// Devices.
constexpr uint16_t kCrt1 = 0x0001, kTv1 = 0x0004, kDfp1 = 0x0008, kCrt2 = 0x0010, kDfp2 = 0x0080, kDfp3 = 0x0200;
// DDC lines (dword register indices of DC_GPIO_DDCn_MASK) and their ids.
constexpr uint16_t kDdc1 = 0x1F90, kDdc2 = 0x1F94, kDdc3 = 0x1F98, kDdc4 = 0x1F9C;
constexpr uint8_t kLine1 = 0x90, kLine2 = 0x91, kLine3 = 0x92, kLine4 = 0x93;
constexpr uint16_t kHpdGpioRegister = 0x7E94 / 4;

struct BoardOptions {
  bool object_table = true;
  bool firmware_info = true;
  bool second_dvi_path = true;    // the DVI-I's TMDS path (without it the DVI-I is analog only)
  uint32_t reference_10khz = 2700;
  uint32_t max_pixel_pll_output_10khz = 120000;
  uint32_t min_pixel_pll_output_10khz = 60000;
  uint16_t max_pixel_clock_10khz = 40000;
  bool router = false;            // the HDMI connector behind a DDC and clock-data router
  bool nutmeg_vga = false;        // the VGA driven by the LVTMA through a Nutmeg bridge
};

inline TableBytes object_header(const BoardOptions& o) {
  TableBytes h(0x200);
  h.u16(0x04, kCrt1 | kTv1 | kDfp1 | kCrt2 | kDfp2 | kDfp3);
  h.u16(0x06, 0x100);   // connectors
  if (o.router) h.u16(0x08, 0x180);   // routers
  h.u16(0x0A, 0x0C0);   // encoders
  h.u16(0x0E, 0x020);   // paths
  uint32_t at = 0x24, count = 0;
  auto add_path = [&](uint16_t tag, uint16_t conn, uint16_t encoder, uint16_t extra = 0) {
    h.u16(at, tag);
    h.u16(at + 2, extra ? 12 : 10);
    h.u16(at + 4, conn);
    h.u16(at + 6, kGpu);
    h.u16(at + 8, encoder);
    if (extra) h.u16(at + 10, extra);
    at += extra ? 12 : 10;
    ++count;
  };
  add_path(kCrt1, kConnDviI, kEncDac1);
  if (o.second_dvi_path) add_path(kDfp1, kConnDviI, kEncTmds1);
  if (o.nutmeg_vga) add_path(kCrt2, kConnVga, kEncLvtma, kEncNutmeg);
  else add_path(kCrt2, kConnVga, kEncDac2);
  add_path(kDfp2, kConnHdmi, kEncUniphyB, o.router ? kRouter : 0);
  add_path(kDfp3, kConnDp, kEncUniphy1);
  add_path(kTv1, kConnSvideo, kEncTv);
  h.u8(0x20, static_cast<uint8_t>(count));
  // Encoders (no records).
  const uint16_t encoders[] = {kEncDac1, kEncTmds1, kEncDac2, kEncUniphyB, kEncUniphy1, kEncTv};
  h.u8(0x0C0, 6);
  for (uint32_t i = 0; i < 6; ++i) {
    h.u16(0x0C4 + 8 * i, encoders[i]);
    h.u16(0x0C8 + 8 * i, 0x0F8);
  }
  h.u8(0x0F8, 0xFF);
  h.u8(0x0F9, 2);
  // Connectors with I2C (type 1) and HPD (type 2) records.
  h.u8(0x100, 5);
  const uint16_t connectors[] = {kConnDviI, kConnVga, kConnHdmi, kConnDp, kConnSvideo};
  const uint16_t records[] = {0x130, 0x140, 0x150, 0x160, 0x170};
  for (uint32_t i = 0; i < 5; ++i) {
    h.u16(0x104 + 8 * i, connectors[i]);
    h.u16(0x108 + 8 * i, records[i]);
  }
  auto i2c_hpd = [&](uint32_t r, uint8_t line, int gpio) {
    h.u8(r, 1); h.u8(r + 1, 4); h.u8(r + 2, line); h.u8(r + 3, 0);
    r += 4;
    if (gpio >= 0) {
      h.u8(r, 2); h.u8(r + 1, 4); h.u8(r + 2, static_cast<uint8_t>(gpio)); h.u8(r + 3, 1);
      r += 4;
    }
    h.u8(r, 0xFF); h.u8(r + 1, 2);
  };
  i2c_hpd(0x130, kLine1, 7);    // DVI-I: DDC1, HPD on GPIO 7 (pin 1)
  i2c_hpd(0x140, kLine2, -1);   // VGA: DDC2, no HPD
  i2c_hpd(0x150, kLine3, 9);    // HDMI: DDC3, HPD on GPIO 9 (pin 2)
  i2c_hpd(0x160, kLine3, 10);   // DP
  h.u8(0x170, 0xFF); h.u8(0x171, 2);
  if (o.router) {
    // One router: sources (the GPU), destinations (the HDMI connector, position 0); an I2C record (DDC4, 8-bit address), the DDC and
    // the clock-data mux records (type, control pins, the state of each position).
    h.u8(0x180, 1);
    h.u16(0x184, kRouter); h.u16(0x186, 0x190); h.u16(0x188, 0x1A0);
    h.u8(0x190, 1); h.u16(0x191, kGpu); h.u8(0x193, 1); h.u16(0x194, kConnHdmi);
    h.u8(0x1A0, 1); h.u8(0x1A1, 4); h.u8(0x1A2, kLine4); h.u8(0x1A3, kRouterAddress << 1);
    h.u8(0x1A4, 0xE); h.u8(0x1A5, 6); h.u8(0x1A6, 0); h.u8(0x1A7, kRouterDdcPins); h.u8(0x1A8, kRouterDdcState); h.u8(0x1A9, 0x02);
    h.u8(0x1AA, 0xF); h.u8(0x1AB, 6); h.u8(0x1AC, 0); h.u8(0x1AD, kRouterCdPins); h.u8(0x1AE, kRouterCdState); h.u8(0x1AF, 0x08);
    h.u8(0x1B0, 0xFF); h.u8(0x1B1, 2);
  }
  return h;
}

inline std::vector<uint8_t> gpio_i2c_body(bool fourth = false) {
  std::vector<uint8_t> b((fourth ? 4 : 3) * 27, 0);
  auto entry = [&](uint32_t i, uint16_t mask_reg, uint8_t id) {
    uint8_t* e = b.data() + i * 27;
    // Clock and data lines share each register: MASK, EN, Y, A at +0, +2, +3, +1 (DC_GPIO_DDCn_MASK, _EN, _Y, _A).
    const uint16_t regs[8] = {mask_reg, static_cast<uint16_t>(mask_reg + 2), static_cast<uint16_t>(mask_reg + 3),
                              static_cast<uint16_t>(mask_reg + 1), mask_reg, static_cast<uint16_t>(mask_reg + 2),
                              static_cast<uint16_t>(mask_reg + 3), static_cast<uint16_t>(mask_reg + 1)};
    for (uint32_t r = 0; r < 8; ++r) {
      e[r * 2] = lo(regs[r]);
      e[r * 2 + 1] = hi(regs[r]);
    }
    e[0x10] = id;
    for (uint32_t s = 0; s < 8; ++s) e[0x11 + s] = static_cast<uint8_t>(s < 4 ? 0 : 8);   // clock bit 0, data bit 8
  };
  entry(0, kDdc1, kLine1);
  entry(1, kDdc2, kLine2);
  entry(2, kDdc3, kLine3);
  if (fourth) entry(3, kDdc4, kLine4);
  return b;
}

inline std::vector<uint8_t> pin_lut_body() {
  std::vector<uint8_t> b;
  auto entry = [&](uint16_t reg, uint8_t shift, uint8_t id) { b.insert(b.end(), {lo(reg), hi(reg), shift, id}); };
  entry(kHpdGpioRegister, 0, 7);    // HPD1
  entry(kHpdGpioRegister, 8, 9);    // HPD2
  entry(kHpdGpioRegister, 16, 10);  // HPD3
  return b;
}

inline std::vector<uint8_t> firmware_info_body(const BoardOptions& o) {
  TableBytes f(0x5C);
  f.u32(0x04, 0x01020304);                       // ulFirmwareRevision
  f.u32(0x08, 50000);                            // default engine clock
  f.u32(0x0C, 70000);                            // default memory clock
  f.u32(0x20, o.max_pixel_pll_output_10khz);     // ulMaxPixelClockPLL_Output
  f.u32(0x38, o.min_pixel_pll_output_10khz);     // ulMinPixelClockPLL_Output
  f.u16(0x48, o.max_pixel_clock_10khz);          // usMaxPixelClock
  f.u16(0x4A, 1000);                             // usMinPixelClockPLL_Input
  f.u16(0x4C, 1350);                             // usMaxPixelClockPLL_Input
  f.u16(0x50, 0x0020);                           // usFirmwareCapability: backlight controlled by the GPU
  f.u16(0x52, static_cast<uint16_t>(o.reference_10khz));
  return f.body();
}

inline std::vector<uint8_t> r600_board_image(const BoardOptions& o = BoardOptions()) {
  namespace data = hardware::amd_atom::data;
  amdatomtest::ImageBuilder ib;
  (void)ib.data(data::kGPIO_I2C_Info, gpio_i2c_body(o.router));
  (void)ib.data(data::kGPIO_Pin_LUT, pin_lut_body());
  if (o.object_table) (void)ib.data(data::kObject_Header, object_header(o).body(), 1, 3);
  if (o.firmware_info) (void)ib.data(data::kFirmwareInfo, firmware_info_body(o), 1, 4);
  return ib.build();
}

// A valid EDID base block (and optional CTA extension) with the given DTDs; checksums filled in.
struct EdidBuilder {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(128, 0);
  EdidBuilder(bool digital = true) {
    const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    for (uint32_t i = 0; i < 8; ++i) bytes[i] = header[i];
    bytes[8] = 0x04; bytes[9] = 0x72;   // manufacturer
    bytes[18] = 1; bytes[19] = 4;       // EDID 1.4
    bytes[20] = digital ? 0xA5 : 0x0E;
    for (uint32_t slot = 0; slot < 4; ++slot) {   // display descriptors (dummy, tag 0x10) until a DTD is placed
      bytes[0x36 + slot * 18 + 3] = 0x10;
    }
  }
  // Writes a DTD for the timing into `at` (18 bytes).
  static void dtd(std::vector<uint8_t>& b, uint32_t at, uint32_t clock_khz, uint32_t ha, uint32_t hfp, uint32_t hsw, uint32_t hbl,
                  uint32_t va, uint32_t vfp, uint32_t vsw, uint32_t vbl, bool hpos, bool vpos, uint8_t extra_flags = 0) {
    const uint32_t c = clock_khz / 10;
    b[at] = lo(c); b[at + 1] = hi(c);
    b[at + 2] = static_cast<uint8_t>(ha); b[at + 3] = static_cast<uint8_t>(hbl);
    b[at + 4] = static_cast<uint8_t>((ha >> 8) << 4 | (hbl >> 8));
    b[at + 5] = static_cast<uint8_t>(va); b[at + 6] = static_cast<uint8_t>(vbl);
    b[at + 7] = static_cast<uint8_t>((va >> 8) << 4 | (vbl >> 8));
    b[at + 8] = static_cast<uint8_t>(hfp); b[at + 9] = static_cast<uint8_t>(hsw);
    b[at + 10] = static_cast<uint8_t>((vfp & 0xF) << 4 | (vsw & 0xF));
    b[at + 11] = static_cast<uint8_t>((hfp >> 8) << 6 | (hsw >> 8) << 4 | (vfp >> 4) << 2 | (vsw >> 4));
    b[at + 12] = b[at + 13] = b[at + 14] = b[at + 15] = b[at + 16] = 0;
    b[at + 17] = static_cast<uint8_t>(0x18 | (vpos ? 4 : 0) | (hpos ? 2 : 0) | extra_flags);
  }
  void base_dtd(uint32_t slot, uint32_t clock_khz, uint32_t ha, uint32_t hfp, uint32_t hsw, uint32_t hbl, uint32_t va, uint32_t vfp,
                uint32_t vsw, uint32_t vbl, bool hpos, bool vpos, uint8_t extra = 0) {
    dtd(bytes, 0x36 + slot * 18, clock_khz, ha, hfp, hsw, hbl, va, vfp, vsw, vbl, hpos, vpos, extra);
  }
  // A CTA extension with an HDMI VSDB (when `hdmi`) and the DTDs added through cta_dtd().
  std::vector<uint8_t> cta = {};
  uint32_t cta_next = 0;
  void add_cta(bool hdmi) {
    cta.assign(128, 0);
    cta[0] = 0x02;
    cta[1] = 0x03;
    uint32_t at = 4;
    if (hdmi) {
      const uint8_t vsdb[] = {0x65, 0x03, 0x0C, 0x00, 0x10, 0x00};   // tag 3, length 5: OUI 00-0C-03, physical address 1.0.0.0
      for (uint8_t v : vsdb) cta[at++] = v;
    }
    cta[2] = static_cast<uint8_t>(at);
    cta_next = at;
    bytes[126] = 1;
  }
  void cta_dtd(uint32_t clock_khz, uint32_t ha, uint32_t hfp, uint32_t hsw, uint32_t hbl, uint32_t va, uint32_t vfp, uint32_t vsw,
               uint32_t vbl, bool hpos, bool vpos) {
    dtd(cta, cta_next, clock_khz, ha, hfp, hsw, hbl, va, vfp, vsw, vbl, hpos, vpos);
    cta_next += 18;
  }
  static void checksum(std::vector<uint8_t>& b, uint32_t base) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum += b[base + i];
    b[base + 127] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  }
  std::vector<uint8_t> build() {
    std::vector<uint8_t> out = bytes;
    checksum(out, 0);
    if (!cta.empty()) {
      out.insert(out.end(), cta.begin(), cta.end());
      checksum(out, 128);
    }
    return out;
  }
};

}  // namespace amdr600test
