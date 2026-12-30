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

// A made-up Evergreen board BIOS for the display tests (AtomBios.md 12.2 to 12.4, 12.11; the public ATOM layouts): an Object_Header
// with a DVI-I (DAC1 and UNIPHY link A paths), an HDMI on UNIPHY link B, a DisplayPort on UNIPHY1 (with an encoder capability record:
// HBR2), a VGA on DAC2 and an S-Video connector (not an output); GPIO_I2C_Info with three DDC lines, GPIO_Pin_LUT with three hot-plug
// pins on DC_GPIO_HPD_A, and FirmwareInfo 1.4. With `bridges` the VGA is driven through a Nutmeg DP-to-VGA bridge on UNIPHY2 link A
// in place of DAC2, and an LVDS connector through a Travis DP-to-LVDS bridge on UNIPHY2 link B (its own fourth DDC line, the bridge's
// AUX). Also an EDID builder, and the sinks the tests put on a DDC line or an AUX channel.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace amdevgtest {

using amdatomtest::hi;
using amdatomtest::lo;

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
constexpr uint16_t kEncDac1 = 0x2115, kEncUniphyA = 0x211E, kEncDac2 = 0x2116, kEncUniphyB = 0x221E, kEncUniphy1 = 0x2120, kEncTv = 0x2118;
constexpr uint16_t kGpu = 0x1100;
constexpr uint16_t kConnLvds = 0x310E, kEncUniphy2 = 0x2121, kEncUniphy2B = 0x2221, kEncNutmeg = 0x2122, kEncTravis = 0x2123;
constexpr uint16_t kLcd1 = 0x0002;
constexpr uint16_t kDdc4 = 0x1924;
constexpr uint8_t kLine4 = 0x93;
constexpr uint16_t kRouter = 0x4101;   // a router object (type 4)
constexpr uint16_t kCrt1 = 0x0001, kTv1 = 0x0004, kDfp1 = 0x0008, kCrt2 = 0x0010, kDfp2 = 0x0080, kDfp3 = 0x0200;
// DDC lines (dword indices of the line's MASK register; EN, Y and A follow it) and their ids.
constexpr uint16_t kDdc1 = 0x1918, kDdc2 = 0x191C, kDdc3 = 0x1920;
constexpr uint8_t kLine1 = 0x90, kLine2 = 0x91, kLine3 = 0x92;
constexpr uint16_t kHpdGpioRegister = 0x64B4 / 4;

struct BoardOptions {
  bool object_table = true;
  bool firmware_info = true;
  bool dvi_digital_path = true;
  uint32_t reference_10khz = 2700;
  uint16_t max_pixel_clock_10khz = 40000;
  // The HDMI path goes through a DDC/data router (an Apple board's GPIO expander) whose destinations are the DVI-I and the HDMI
  // connector; `router_i2c` false leaves out its I2C record, `router_line` is the GPIO_I2C_Info line of that record.
  bool hdmi_router = false;
  bool router_i2c = true;
  uint8_t router_line = 0x91;
  // The Nutmeg VGA and the Travis LVDS (see the header); the bridges' object ids (their instance in bits 10:8).
  bool bridges = false;
  uint16_t nutmeg = kEncNutmeg;
  uint16_t travis = kEncTravis;
};

inline TableBytes object_header(const BoardOptions& o) {
  TableBytes h(0x200);
  h.u16(0x04, static_cast<uint16_t>(kCrt1 | kTv1 | kDfp1 | kCrt2 | kDfp2 | kDfp3 | (o.bridges ? kLcd1 : 0)));
  h.u16(0x06, 0x100);   // connectors
  h.u16(0x0A, 0x0C0);   // encoders
  h.u16(0x0E, 0x020);   // paths
  uint32_t at = 0x24, count = 0;
  auto add_path = [&](uint16_t tag, uint16_t conn, uint16_t encoder) {
    h.u16(at, tag);
    h.u16(at + 2, 10);
    h.u16(at + 4, conn);
    h.u16(at + 6, kGpu);
    h.u16(at + 8, encoder);
    at += 10;
    ++count;
  };
  add_path(kCrt1, kConnDviI, kEncDac1);
  if (o.dvi_digital_path) add_path(kDfp1, kConnDviI, kEncUniphyA);
  if (o.hdmi_router) {
    h.u16(at, kDfp2);
    h.u16(at + 2, 12);
    h.u16(at + 4, kConnHdmi);
    h.u16(at + 6, kGpu);
    h.u16(at + 8, kEncUniphyB);
    h.u16(at + 10, kRouter);
    at += 12;
    ++count;
  } else {
    add_path(kDfp2, kConnHdmi, kEncUniphyB);
  }
  add_path(kDfp3, kConnDp, kEncUniphy1);
  auto add_bridge_path = [&](uint16_t tag, uint16_t conn, uint16_t encoder, uint16_t bridge) {
    h.u16(at, tag);
    h.u16(at + 2, 12);
    h.u16(at + 4, conn);
    h.u16(at + 6, kGpu);
    h.u16(at + 8, encoder);
    h.u16(at + 10, bridge);
    at += 12;
    ++count;
  };
  if (o.bridges) {
    add_bridge_path(kCrt2, kConnVga, kEncUniphy2, o.nutmeg);
  } else {
    add_path(kCrt2, kConnVga, kEncDac2);
  }
  add_path(kTv1, kConnSvideo, kEncTv);
  if (o.bridges) add_bridge_path(kLcd1, kConnLvds, kEncUniphy2B, o.travis);
  h.u8(0x20, static_cast<uint8_t>(count));
  // Encoders: UNIPHY1 has an encoder capability record (type 20: HBR2 capable and enabled).
  const uint16_t encoders[] = {kEncDac1, kEncUniphyA, kEncDac2, kEncUniphyB, kEncUniphy1, kEncTv};
  h.u8(0x0C0, 6);
  for (uint32_t i = 0; i < 6; ++i) {
    h.u16(0x0C4 + 8 * i, encoders[i]);
    h.u16(0x0C8 + 8 * i, encoders[i] == kEncUniphy1 ? 0x0F0 : 0x0F8);
  }
  h.u8(0x0F0, 20); h.u8(0x0F1, 6); h.u16(0x0F2, 0x0003); h.u16(0x0F4, 0);
  h.u8(0x0F6, 0xFF); h.u8(0x0F7, 2);
  h.u8(0x0F8, 0xFF); h.u8(0x0F9, 2);
  // Connectors with I2C (type 1) and HPD (type 2) records.
  const uint32_t connector_count = o.bridges ? 6 : 5;
  h.u8(0x100, static_cast<uint8_t>(connector_count));
  const uint16_t connectors[] = {kConnDviI, kConnVga, kConnHdmi, kConnDp, kConnSvideo, kConnLvds};
  const uint16_t records[] = {0x138, 0x148, 0x158, 0x168, 0x178, 0x188};
  for (uint32_t i = 0; i < connector_count; ++i) {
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
  i2c_hpd(0x138, kLine1, 7);    // DVI-I: DDC1, HPD1
  i2c_hpd(0x148, kLine2, -1);   // VGA: DDC2 (the Nutmeg's AUX with `bridges`), no pin
  i2c_hpd(0x158, kLine3, 9);    // HDMI: DDC3, HPD2
  i2c_hpd(0x168, kLine3, 10);   // DP: DDC3 (its AUX id), HPD3
  h.u8(0x178, 0xFF); h.u8(0x179, 2);
  if (o.bridges) i2c_hpd(0x188, kLine4, -1);   // LVDS: DDC4 (the Travis's AUX), no pin
  if (o.hdmi_router) {
    // The router object table: one router, its source and destination list, then its records (I2C at 0xE8, the DDC mux on pins 0x03
    // with states 0x02 for the DVI-I and 0x01 for the HDMI connector, the clock/data mux on pins 0x0C with 0x08 and 0x04).
    h.u16(0x08, 0x1A0);
    h.u8(0x1A0, 1);
    h.u16(0x1A4, kRouter); h.u16(0x1A6, 0x1B0); h.u16(0x1A8, 0x1C0);
    h.u8(0x1B0, 1); h.u16(0x1B1, kGpu);
    h.u8(0x1B3, 2); h.u16(0x1B4, kConnDviI); h.u16(0x1B6, kConnHdmi);
    uint32_t r = 0x1C0;
    if (o.router_i2c) {
      h.u8(r, 1); h.u8(r + 1, 4); h.u8(r + 2, o.router_line); h.u8(r + 3, 0xE8);
      r += 4;
    }
    h.u8(r, 0x0E); h.u8(r + 1, 6); h.u8(r + 2, 0); h.u8(r + 3, 0x03); h.u8(r + 4, 0x02); h.u8(r + 5, 0x01);
    r += 6;
    h.u8(r, 0x0F); h.u8(r + 1, 6); h.u8(r + 2, 0); h.u8(r + 3, 0x0C); h.u8(r + 4, 0x08); h.u8(r + 5, 0x04);
    r += 6;
    h.u8(r, 0xFF); h.u8(r + 1, 2);
  }
  return h;
}

inline std::vector<uint8_t> gpio_i2c_body(bool fourth_line = false) {
  std::vector<uint8_t> b((fourth_line ? 4 : 3) * 27, 0);
  auto entry = [&](uint32_t i, uint16_t mask_reg, uint8_t id) {
    uint8_t* e = b.data() + i * 27;
    // Clock and data share each register: MASK, EN, Y, A at +0, +1, +2, +3.
    const uint16_t regs[8] = {mask_reg, static_cast<uint16_t>(mask_reg + 1), static_cast<uint16_t>(mask_reg + 2),
                              static_cast<uint16_t>(mask_reg + 3), mask_reg, static_cast<uint16_t>(mask_reg + 1),
                              static_cast<uint16_t>(mask_reg + 2), static_cast<uint16_t>(mask_reg + 3)};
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
  if (fourth_line) entry(3, kDdc4, kLine4);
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
  f.u32(0x04, 0x01020304);
  f.u32(0x08, 72500);                  // default engine clock
  f.u32(0x0C, 100000);                 // default memory clock
  f.u32(0x20, 120000);                 // ulMaxPixelClockPLL_Output
  f.u32(0x38, 60000);                  // ulMinPixelClockPLL_Output
  f.u16(0x48, o.max_pixel_clock_10khz);
  f.u16(0x4A, 1000);
  f.u16(0x4C, 1350);
  f.u16(0x50, 0x0000);                 // usFirmwareCapability
  f.u16(0x52, static_cast<uint16_t>(o.reference_10khz));
  return f.body();
}

inline std::vector<uint8_t> evergreen_board_image(const BoardOptions& o = BoardOptions()) {
  namespace data = hardware::amd_atom::data;
  amdatomtest::ImageBuilder ib;
  (void)ib.data(data::kGPIO_I2C_Info, gpio_i2c_body(o.bridges));
  (void)ib.data(data::kGPIO_Pin_LUT, pin_lut_body());
  if (o.object_table) (void)ib.data(data::kObject_Header, object_header(o).body(), 1, 3);
  if (o.firmware_info) (void)ib.data(data::kFirmwareInfo, firmware_info_body(o), 1, 4);
  return ib.build();
}

// An EDID base block (and an optional CTA extension) with the given detailed timings; checksums filled in.
struct EdidBuilder {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(128, 0);
  std::vector<uint8_t> cta;
  uint32_t cta_next = 0;
  explicit EdidBuilder(bool digital = true) {
    const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    for (uint32_t i = 0; i < 8; ++i) bytes[i] = header[i];
    bytes[8] = 0x04; bytes[9] = 0x72;
    bytes[18] = 1; bytes[19] = 4;
    bytes[20] = digital ? 0xA5 : 0x0E;   // digital: 8 bits per colour, DisplayPort interface
    for (uint32_t slot = 0; slot < 4; ++slot) bytes[0x36 + slot * 18 + 3] = 0x10;   // dummy display descriptors
  }
  static void dtd(std::vector<uint8_t>& b, uint32_t at, uint32_t clock_khz, uint32_t ha, uint32_t hfp, uint32_t hsw, uint32_t hbl,
                  uint32_t va, uint32_t vfp, uint32_t vsw, uint32_t vbl, bool hpos, bool vpos, uint8_t extra = 0) {
    const uint32_t c = clock_khz / 10;
    b[at] = lo(c); b[at + 1] = hi(c);
    b[at + 2] = static_cast<uint8_t>(ha); b[at + 3] = static_cast<uint8_t>(hbl);
    b[at + 4] = static_cast<uint8_t>((ha >> 8) << 4 | (hbl >> 8));
    b[at + 5] = static_cast<uint8_t>(va); b[at + 6] = static_cast<uint8_t>(vbl);
    b[at + 7] = static_cast<uint8_t>((va >> 8) << 4 | (vbl >> 8));
    b[at + 8] = static_cast<uint8_t>(hfp); b[at + 9] = static_cast<uint8_t>(hsw);
    b[at + 10] = static_cast<uint8_t>((vfp & 0xF) << 4 | (vsw & 0xF));
    b[at + 11] = static_cast<uint8_t>((hfp >> 8) << 6 | (hsw >> 8) << 4 | (vfp >> 4) << 2 | (vsw >> 4));
    for (uint32_t i = 12; i < 17; ++i) b[at + i] = 0;
    b[at + 17] = static_cast<uint8_t>(0x18 | (vpos ? 4 : 0) | (hpos ? 2 : 0) | extra);
  }
  void base_dtd(uint32_t slot, uint32_t clock_khz, uint32_t ha, uint32_t hfp, uint32_t hsw, uint32_t hbl, uint32_t va, uint32_t vfp,
                uint32_t vsw, uint32_t vbl, bool hpos, bool vpos, uint8_t extra = 0) {
    dtd(bytes, 0x36 + slot * 18, clock_khz, ha, hfp, hsw, hbl, va, vfp, vsw, vbl, hpos, vpos, extra);
  }
  // A CTA extension: basic audio, an HDMI vendor block (with DC_30bit and a maximum TMDS clock when given) and the DTDs of cta_dtd().
  void add_cta(bool hdmi, bool audio = false, uint32_t max_tmds_mhz = 0) {
    cta.assign(128, 0);
    cta[0] = 0x02;
    cta[1] = 0x03;
    cta[3] = audio ? 0x40 : 0;
    uint32_t at = 4;
    if (hdmi) {
      if (max_tmds_mhz != 0) {
        const uint8_t vsdb[] = {0x67, 0x03, 0x0C, 0x00, 0x10, 0x00, 0x10, static_cast<uint8_t>(max_tmds_mhz / 5)};
        for (uint8_t v : vsdb) cta[at++] = v;
      } else {
        const uint8_t vsdb[] = {0x65, 0x03, 0x0C, 0x00, 0x10, 0x00};
        for (uint8_t v : vsdb) cta[at++] = v;
      }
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
  std::vector<uint8_t> build() const {
    std::vector<uint8_t> out = bytes;
    checksum(out, 0);
    if (!cta.empty()) {
      out.insert(out.end(), cta.begin(), cta.end());
      checksum(out, 128);
    }
    return out;
  }
};

// A monitor on a DDC line (or behind I2C over AUX): the EDID at 0x50 with the segment pointer at 0x30.
class FakeEdidSink final : public hardware::II2cBus {
 public:
  std::vector<uint8_t> edid;
  bool present = true;
  uint32_t transfers = 0;
  bool transfer(ArrayView<Message> messages) override {
    ++transfers;
    if (!present) return false;
    for (Message& m : messages) {
      if (m.address == 0x30 && !m.read && m.data.size() >= 1) {
        segment_ = m.data[0];
      } else if (m.address == 0x50 && !m.read && m.data.size() >= 1) {
        offset_ = m.data[0];
      } else if (m.address == 0x50 && m.read) {
        for (uint64_t i = 0; i < m.data.size(); ++i) {
          const size_t at = size_t{segment_} * 256 + offset_ + i;
          m.data[i] = at < edid.size() ? edid[at] : 0xFF;
        }
        offset_ = static_cast<uint8_t>(offset_ + m.data.size());
      } else {
        return false;
      }
    }
    segment_ = 0;
    return true;
  }

 private:
  uint8_t segment_ = 0, offset_ = 0;
};

// A DisplayPort sink's DPCD (what a native AUX read returns; writes are kept).
class FakeDpcdSink final : public hardware::IDpcdAux {
 public:
  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x800, 0);
  bool present = true;
  uint32_t writes = 0;
  FakeDpcdSink() {
    dpcd[0x000] = 0x12;   // DPCD 1.2
    dpcd[0x001] = 0x14;   // HBR2
    dpcd[0x002] = 0x84;   // 4 lanes, enhanced framing
    dpcd[0x003] = 0x01;
  }
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (!present || address + out.size() > dpcd.size()) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (!present || address + data.size() > dpcd.size()) return false;
    ++writes;
    for (uint64_t i = 0; i < data.size(); ++i) dpcd[address + i] = data[i];
    return true;
  }
};

}  // namespace amdevgtest
