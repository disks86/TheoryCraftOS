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

// The NV30/NV40 display against docs/Hardware/Nvidia/NV30NV40.md section 12: the output list and connectors from the DCB, the EDID
// detailed timings (with truncation and bit-flip cases), the VESA fall-back modes, the FIFO values, PLL_COEFF_SELECT, the flat-panel
// timing generator, the cursor upload rule; then the display on a BAR0 model: detection (EDID, DAC load), the analog and TMDS mode sets
// (CRTC, FIFO, START, PLL select, DACCLK, TMDS routing, TEST_CONTROL, the VBIOS scripts, the SiI 164), the refusals, DPMS with the panel
// timing generator, the palette, the cursor, page flips and vblank; and the display device (modes, framebuffer, connectors).
//
// Assumptions of the models (written from section 12, not from the driver): a DAC's TEST_CONTROL reads bit 28 while the board has a load
// on it, its DACCLK has bit 0 set and the chosen head's TEST_CONTROL has bit 12; the DDC bus answers a write of the offset followed by a
// read at 0x50 from the monitor's EDID bytes, and refuses the E-DDC segment pointer at 0x30 (it has none); VGA ports other than the CRTC
// files are plain registers.
#include <cstring>
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30I2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Display.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayDevice.hpp"
#include "DmaArena.hpp"

using namespace hardware::nv_nv30;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
namespace nv04 = hardware::nv_evo::nv04;
using hardware::ConnectorType;

namespace {

// ---- Fixtures ----

vb::NvVbiosDcbOutput dcb(uint8_t index, uint8_t type, uint8_t connector, uint8_t or_mask, uint8_t heads, uint8_t i2c, uint8_t location = 0) {
  vb::NvVbiosDcbOutput o;
  o.index = index;
  o.type = type;
  o.connector = connector;
  o.or_mask = or_mask;
  o.heads = heads;
  o.i2c_index = i2c;
  o.location = location;
  return o;
}

void put_dtd(uint8_t* d, uint32_t khz, uint32_t ha, uint32_t hb, uint32_t hso, uint32_t hspw, uint32_t va, uint32_t vb_, uint32_t vso, uint32_t vspw,
             uint8_t flags) {
  const uint32_t clock = khz / 10;
  d[0] = clock & 0xff;
  d[1] = clock >> 8;
  d[2] = ha & 0xff;
  d[3] = hb & 0xff;
  d[4] = static_cast<uint8_t>((ha >> 8) << 4 | (hb >> 8));
  d[5] = va & 0xff;
  d[6] = vb_ & 0xff;
  d[7] = static_cast<uint8_t>((va >> 8) << 4 | (vb_ >> 8));
  d[8] = hso & 0xff;
  d[9] = hspw & 0xff;
  d[10] = static_cast<uint8_t>((vso & 0xf) << 4 | (vspw & 0xf));
  d[11] = static_cast<uint8_t>((hso >> 8) << 6 | (hspw >> 8) << 4 | (vso >> 4) << 2 | (vspw >> 4));
  d[17] = flags;
}

void checksum(uint8_t* block) {
  uint32_t sum = 0;
  for (int i = 0; i < 127; ++i) sum += block[i];
  block[127] = static_cast<uint8_t>(0x100 - (sum & 0xff));
}

// A digital EDID 1.4 with 1920x1080@60 preferred, 1280x1024@60 second, and a CTA extension with 1280x720@60.
std::vector<uint8_t> make_edid(bool digital, bool extension = true) {
  std::vector<uint8_t> e(extension ? 256 : 128, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  memcpy(e.data(), header, 8);
  e[18] = 1;
  e[19] = 4;
  e[20] = digital ? 0xa5 : 0x00;
  e[24] = 0x0a;   // preferred timing
  put_dtd(&e[54], 148500, 1920, 280, 88, 44, 1080, 45, 4, 5, 0x1e);    // +h +v digital separate
  put_dtd(&e[72], 108000, 1280, 408, 48, 112, 1024, 42, 1, 3, 0x1e);
  e[90 + 3] = 0xfc;   // a display descriptor (monitor name): clock 0
  e[126] = extension ? 1 : 0;
  checksum(e.data());
  if (extension) {
    uint8_t* x = &e[128];
    x[0] = 0x02;
    x[1] = 0x03;
    x[2] = 4;
    put_dtd(&x[4], 74250, 1280, 370, 110, 40, 720, 30, 5, 5, 0x1e);
    checksum(x);
  }
  return e;
}

class FakeBios final : public ev::INvEvoBios {
 public:
  std::vector<std::pair<uint32_t, uint32_t>> vpll;   // (head, kHz)
  ev::NvEvoStatus vpll_answer = ev::NvEvoStatus::Ok;
  uint32_t gpio_count() const override { return 0; }
  bool gpio_entry(uint32_t, ev::NvEvoGpioEntry&) const override { return false; }
  bool ccb_entry(uint32_t, ev::NvEvoCcbEntry&) const override { return false; }
  uint8_t ccb_primary() const override { return 0; }
  uint8_t ccb_secondary() const override { return 1; }
  uint32_t dcb_output_count() const override { return 0; }
  bool dcb_output(uint32_t, ev::NvEvoDcbOutput&) const override { return false; }
  ev::NvEvoStatus run_ied_script(const ev::NvEvoIedRequest&) override { return ev::NvEvoStatus::NotFound; }
  ev::NvEvoStatus set_vpll(uint32_t head, uint32_t khz) override {
    vpll.push_back({head, khz});
    return vpll_answer;
  }
  bool vpll_limits(uint32_t, ev::NvEvoPllLimits&) const override { return false; }
  bool lvds_panel(ev::NvEvoPanelInfo&) const override { return false; }
  uint32_t dac_load_value() const override { return 0; }
  uint32_t tv_dac_load_value() const override { return 0; }
  ev::NvEvoStatus dp_info(const ev::NvEvoDpOutputKey&, ev::NvEvoDpInfo&) const override { return ev::NvEvoStatus::NotFound; }
  ev::NvEvoStatus run_dp_script(const ev::NvEvoDpOutputKey&, ev::NvEvoDpScript) override { return ev::NvEvoStatus::NotFound; }
  bool dp_list_entry(const ev::NvEvoDpOutputKey&, ev::NvEvoDpList, uint32_t, ev::NvEvoDpListEntry&) const override { return false; }
  ev::NvEvoStatus run_script_at(const ev::NvEvoDpOutputKey&, uint16_t) override { return ev::NvEvoStatus::Ok; }
  bool dp_drive_level(const ev::NvEvoDpOutputKey&, uint8_t, uint8_t, uint8_t, ev::NvEvoDpDriveLevel&) const override { return false; }
};

class FakeScripts final : public INv30OutputScripts {
 public:
  struct Run {
    char kind;   // 't' TMDS, 'l' LVDS
    uint32_t head, khz;
    int op;
  };
  std::vector<Run> runs;
  Nv30Status answer = Nv30Status::Ok;
  bool has_panel = false;
  vb::NvVbiosLvdsPanel panel;
  Nv30Status run_tmds(const vb::NvVbiosDcbOutput&, uint32_t head, uint32_t khz, bool* dual) override {
    *dual = false;
    runs.push_back({'t', head, khz, 0});
    return answer;
  }
  Nv30Status run_lvds(vb::NvVbiosLvdsOp op, const vb::NvVbiosDcbOutput&, uint32_t head, uint32_t khz) override {
    runs.push_back({'l', head, khz, static_cast<int>(op)});
    return answer;
  }
  bool lvds_panel(uint32_t, uint8_t, vb::NvVbiosLvdsPanel* out) override {
    if (has_panel) *out = panel;
    return has_panel;
  }
  uint32_t min_front_porch() const override { return 0x4b; }
};

class FakeDdc final : public INv30DdcBus {
 public:
  std::vector<uint8_t> edid;
  uint32_t reads = 0;
  vb::NvVbiosI2cStatus write(uint8_t address7, ConstByteView) override {
    return address7 == 0x50 && !edid.empty() ? vb::NvVbiosI2cStatus::Ok : vb::NvVbiosI2cStatus::Nack;
  }
  vb::NvVbiosI2cStatus write_read(uint8_t address7, ConstByteView data, ByteView out) override {
    if (address7 != 0x50 || edid.empty() || data.size() != 1) return vb::NvVbiosI2cStatus::Nack;
    ++reads;
    for (uint64_t i = 0; i < out.size(); ++i) {
      const uint64_t at = data[0] + i;
      out[i] = at < edid.size() ? edid[at] : 0xff;
    }
    return vb::NvVbiosI2cStatus::Ok;
  }
};

class FakeBuses final : public INv30DisplayBuses {
 public:
  std::map<uint8_t, FakeDdc*> ddcs;
  std::map<uint8_t, nv30test::FakeI2cBus*> i2cs;
  nv30test::FakeI2cBus* primary_bus = nullptr;
  INv30I2cBus* i2c(uint8_t index) override {
    auto f = i2cs.find(index);
    return f == i2cs.end() ? nullptr : f->second;
  }
  INv30DdcBus* ddc(uint8_t index) override {
    auto f = ddcs.find(index);
    return f == ddcs.end() ? nullptr : f->second;
  }
  INv30I2cBus* primary() override { return primary_bus; }
};

class FakeFlipChannel final : public INv30FlipChannel {
 public:
  struct M {
    uint32_t sub, method;
    std::vector<uint32_t> data;
  };
  std::vector<M> methods;
  uint32_t kicks = 0, reserved = 0;
  Nv30Status reserve_answer = Nv30Status::Ok;
  Nv30Status reserve_words(uint32_t words) override {
    reserved += words;
    return reserve_answer;
  }
  Nv30Status method(uint32_t sub, uint32_t method, ArrayView<const uint32_t> data) override {
    methods.push_back({sub, method, std::vector<uint32_t>(data.begin(), data.end())});
    return Nv30Status::Ok;
  }
  void kick() override { ++kicks; }
};

ev::NvEvoNv04Config nv04_config(uint8_t chipset, uint16_t pci) {
  ev::NvEvoNv04Config c;
  const auto evo = ev::nv_evo_identify_chipset(chipset);
  CHECK(evo.has_value());
  if (evo.has_value()) CHECK(ev::nv_evo_nv04_config(evo.value(), pci, c) == ev::NvEvoStatus::Ok);
  return c;
}

// A board with a DVI-I connector (CRT OR A + TMDS OR A, DDC 0), a VGA connector (CRT OR C, no DDC), a TV (OR A) and a DP entry the
// family does not drive.
struct Board {
  static constexpr uint64_t kVram = 64ull << 20;
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena allocator{1ull << 20};
  FakeBios bios;
  FakeScripts scripts;
  FakeBuses buses;
  FakeDdc ddc0;
  nv30test::FakeI2cBus primary;
  Nv30Chip chip;
  uint16_t pci;
  ev::NvEvoNv04Config config;
  hardware::nv_evo::NvEvoNv04Vga vga;
  std::vector<vb::NvVbiosDcbOutput> outputs;
  bool load[2] = {false, false};
  Nv30Display display;

  explicit Board(uint8_t chipset = 0x43, uint16_t pci_device = 0x0140, std::vector<vb::NvVbiosDcbOutput> list = {})
      : chip(nv30test::chip(chipset)), pci(pci_device), config(nv04_config(chipset, pci_device)), vga(bar0, time, config) {
    outputs = list.empty() ? std::vector<vb::NvVbiosDcbOutput>{dcb(0, vb::kDcbOutputAnalog, 0, 0x1, 0x3, 0),
                                                               dcb(1, vb::kDcbOutputTmds, 0, 0x1, 0x3, 0),
                                                               dcb(2, vb::kDcbOutputAnalog, 1, 0x4, 0x3, 0xf),
                                                               dcb(3, vb::kDcbOutputTv, 2, 0x1, 0x3, 1),
                                                               dcb(4, vb::kDcbOutputDp, 3, 0x1, 0x3, 2)}
                           : list;
    buses.ddcs[0] = &ddc0;
    buses.primary_bus = &primary;
    for (uint32_t d = 0; d < 2; ++d) {
      const uint32_t off = d * 0x68u;
      bar0.registers.define(tvreg::kTestControl + off).on_read([this, d, off](uint64_t v) {
        uint32_t value = static_cast<uint32_t>(v) & ~tvreg::kTestSenseAllHigh;
        const uint32_t dacclk = static_cast<uint32_t>(bar0.registers.peek(tvreg::kDacClk + off));
        const uint32_t head = (dacclk >> 8) & 1u;
        const uint32_t ht = static_cast<uint32_t>(bar0.registers.peek(tvreg::kTestControl + head * 0x2000u));
        if ((v & tvreg::kTestDacPowerDown) == 0 && (dacclk & 1u) && (ht & tvreg::kTestTpInsEn) && load[d]) value |= tvreg::kTestSenseAllHigh;
        return value;
      });
    }
  }

  Nv30Status init() {
    Nv30DisplaySetup s;
    s.allocator = &allocator;
    s.vga = &vga;
    s.bios = &bios;
    s.scripts = &scripts;
    s.buses = &buses;
    s.chip = &chip;
    s.pci_device = pci;
    s.vram_bytes = kVram;
    s.dcb = ArrayView<const vb::NvVbiosDcbOutput>(outputs.data(), outputs.size());
    return display.init(s);
  }
};

ev::NvEvoNv04Mode mode_1024() {
  ev::NvEvoNv04Mode m;
  m.clock_khz = 65000;
  m.hdisplay = 1024;
  m.hsync_start = 1048;
  m.hsync_end = 1184;
  m.htotal = 1344;
  m.vdisplay = 768;
  m.vsync_start = 771;
  m.vsync_end = 777;
  m.vtotal = 806;
  m.polarity_given = true;
  m.hsync_negative = m.vsync_negative = true;
  return m;
}

Nv30Surface surface_for(uint32_t w, uint32_t h, uint32_t offset = 0) {
  Nv30Surface s;
  s.offset = offset;
  s.pitch = Nv30DisplayDevice::pitch_for(w);
  s.depth = 24;
  s.width = w;
  s.height = h;
  return s;
}

// ---- Pure functions ----

void output_list() {
  Nv30OutputList list;
  std::vector<vb::NvVbiosDcbOutput> v = {dcb(0, vb::kDcbOutputAnalog, 0, 1, 3, 0), dcb(1, vb::kDcbOutputTmds, 0, 1, 3, 0),
                                          dcb(2, vb::kDcbOutputAnalog, 1, 4, 3, 1),  dcb(3, vb::kDcbOutputTv, 2, 1, 3, 2),
                                          dcb(4, vb::kDcbOutputLvds, 3, 1, 1, 3),    dcb(5, vb::kDcbOutputDp, 4, 1, 3, 4),
                                          dcb(6, vb::kDcbOutputUnused, 5, 1, 3, 5)};
  v[3].tv_component = true;
  CHECK(list.build(ArrayView<const vb::NvVbiosDcbOutput>(v.data(), v.size())) == Nv30Status::Ok);
  CHECK(list.output_count() == 5 && list.connector_count() == 4 && list.skipped() == 2);
  CHECK(list.connector(0)->type == ConnectorType::Dvi && list.connector(0)->output_count == 2 && list.connector(0)->ddc == 0);
  CHECK(strcmp(list.connector(0)->name, "DVI-1") == 0);
  CHECK(list.connector(1)->type == ConnectorType::Vga && strcmp(list.connector(1)->name, "VGA-1") == 0 && list.connector(1)->ddc == 1);
  CHECK(list.connector(2)->type == ConnectorType::Component && list.connector(2)->ddc == Nv30Connector::kNoDdc);   // a TV bus is no DDC
  CHECK(list.connector(3)->type == ConnectorType::Internal && strcmp(list.connector(3)->name, "LVDS-1") == 0);
  CHECK(list.output(1)->kind == Nv30OutputKind::Tmds && list.output(1)->connector == 0);
  CHECK(list.output(5) == nullptr && list.connector(4) == nullptr);
  // HDMI where the DFP entry allows it and nothing analog shares the connector; numbering per type.
  std::vector<vb::NvVbiosDcbOutput> w = {dcb(0, vb::kDcbOutputTmds, 0, 1, 3, 0), dcb(1, vb::kDcbOutputAnalog, 1, 1, 3, 1),
                                          dcb(2, vb::kDcbOutputAnalog, 2, 4, 3, 2)};
  w[0].dfp_hdmi_allowed = true;
  CHECK(list.build(ArrayView<const vb::NvVbiosDcbOutput>(w.data(), w.size())) == Nv30Status::Ok);
  CHECK(list.connector(0)->type == ConnectorType::Hdmi && strcmp(list.connector(2)->name, "VGA-2") == 0);
  // Limits: five outputs on one connector, seventeen outputs, nine connectors.
  std::vector<vb::NvVbiosDcbOutput> same(5, dcb(0, vb::kDcbOutputAnalog, 0, 1, 3, 0));
  CHECK(list.build(ArrayView<const vb::NvVbiosDcbOutput>(same.data(), same.size())) == Nv30Status::BadArgument);
  std::vector<vb::NvVbiosDcbOutput> many;
  for (uint8_t i = 0; i < 9; ++i) many.push_back(dcb(i, vb::kDcbOutputAnalog, i, 1, 3, 0));
  CHECK(list.build(ArrayView<const vb::NvVbiosDcbOutput>(many.data(), many.size())) == Nv30Status::BadArgument);
  CHECK(list.build(ArrayView<const vb::NvVbiosDcbOutput>()) == Nv30Status::Ok && list.connector_count() == 0);
}

void edid_timings() {
  const std::vector<uint8_t> e = make_edid(true);
  Nv30Mode modes[8];
  const uint32_t n = nv30_edid_modes(ConstByteView(e.data(), e.size()), ArrayView<Nv30Mode>(modes, 8));
  CHECK(n == 3);
  CHECK(modes[0].preferred && modes[0].timing.hdisplay == 1920 && modes[0].timing.hsync_start == 2008 && modes[0].timing.hsync_end == 2052 &&
        modes[0].timing.htotal == 2200);
  CHECK(modes[0].timing.vdisplay == 1080 && modes[0].timing.vsync_start == 1084 && modes[0].timing.vsync_end == 1089 && modes[0].timing.vtotal == 1125);
  CHECK(modes[0].timing.clock_khz == 148500 && modes[0].timing.polarity_given && !modes[0].timing.hsync_negative && !modes[0].timing.vsync_negative);
  CHECK(modes[0].refresh_millihz == 60000);
  CHECK(!modes[1].preferred && modes[1].timing.hdisplay == 1280 && modes[1].timing.vdisplay == 1024);
  CHECK(modes[2].timing.hdisplay == 1280 && modes[2].timing.vdisplay == 720 && modes[2].timing.clock_khz == 74250);
  // The output fills up.
  CHECK(nv30_edid_modes(ConstByteView(e.data(), e.size()), ArrayView<Nv30Mode>(modes, 2)) == 2);
  // An interlaced 1920x1080 field timing: frame lines, odd total, field rate.
  uint8_t d[18] = {};
  put_dtd(d, 74250, 1920, 280, 88, 44, 540, 22, 2, 5, 0x9e);
  Nv30Mode m;
  CHECK(nv30_edid_detailed_timing(ConstByteView(d, 18), &m));
  CHECK(m.timing.interlaced && m.timing.vdisplay == 1080 && m.timing.vsync_start == 1084 && m.timing.vsync_end == 1094 && m.timing.vtotal == 1125);
  CHECK(m.refresh_millihz == 60000);
  // Analog composite sync: no polarity.
  put_dtd(d, 65000, 1024, 320, 24, 136, 768, 38, 3, 6, 0x00);
  CHECK(nv30_edid_detailed_timing(ConstByteView(d, 18), &m) && !m.timing.polarity_given);
  // A negative-polarity digital timing.
  put_dtd(d, 65000, 1024, 320, 24, 136, 768, 38, 3, 6, 0x18);
  CHECK(nv30_edid_detailed_timing(ConstByteView(d, 18), &m) && m.timing.hsync_negative && m.timing.vsync_negative);
  // Refusals: sync beyond the blanking, zero sizes, a display descriptor, a short descriptor.
  put_dtd(d, 65000, 1024, 100, 80, 40, 768, 38, 3, 6, 0x1e);
  CHECK(!nv30_edid_detailed_timing(ConstByteView(d, 18), &m));
  put_dtd(d, 65000, 0, 320, 24, 136, 768, 38, 3, 6, 0x1e);
  CHECK(!nv30_edid_detailed_timing(ConstByteView(d, 18), &m));
  put_dtd(d, 0, 1024, 320, 24, 136, 768, 38, 3, 6, 0x1e);
  CHECK(!nv30_edid_detailed_timing(ConstByteView(d, 18), &m));
  CHECK(!nv30_edid_detailed_timing(ConstByteView(d, 17), &m));
  // A base block without the extension; an extension of another tag; a broken extension checksum.
  const std::vector<uint8_t> base = make_edid(true, false);
  CHECK(nv30_edid_modes(ConstByteView(base.data(), base.size()), ArrayView<Nv30Mode>(modes, 8)) == 2);
  std::vector<uint8_t> other = e;
  other[128] = 0x70;   // DisplayID
  checksum(&other[128]);
  CHECK(nv30_edid_modes(ConstByteView(other.data(), other.size()), ArrayView<Nv30Mode>(modes, 8)) == 2);
  std::vector<uint8_t> bad = e;
  bad[200] ^= 0x01;
  CHECK(nv30_edid_modes(ConstByteView(bad.data(), bad.size()), ArrayView<Nv30Mode>(modes, 8)) == 2);
  // The extension count says more blocks than the reader gave.
  std::vector<uint8_t> count = base;
  count[126] = 3;
  checksum(count.data());
  CHECK(nv30_edid_modes(ConstByteView(count.data(), count.size()), ArrayView<Nv30Mode>(modes, 8)) == 2);
  // A DTD offset beyond the block.
  std::vector<uint8_t> off = e;
  off[130] = 200 & 0x7f;   // 72: descriptors start inside the data block area
  checksum(&off[128]);
  (void)nv30_edid_modes(ConstByteView(off.data(), off.size()), ArrayView<Nv30Mode>(modes, 8));
  // Truncation at every length and every single-bit flip: never more modes than the intact EDID, never out of bounds.
  for (size_t len = 0; len <= e.size(); ++len) {
    const uint32_t k = nv30_edid_modes(ConstByteView(e.data(), len), ArrayView<Nv30Mode>(modes, 8));
    CHECK(k <= 3);
    if (len < 128) CHECK(k == 0);
  }
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = e;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const uint32_t k = nv30_edid_modes(ConstByteView(f.data(), f.size()), ArrayView<Nv30Mode>(modes, 8));
      CHECK(k <= 3);
      if (byte < 128) CHECK(k == 0);   // the base block's checksum catches every single-bit flip
    }
  }
  // Duplicates are left out.
  std::vector<uint8_t> dup = make_edid(true, false);
  memcpy(&dup[72], &dup[54], 18);
  checksum(dup.data());
  CHECK(nv30_edid_modes(ConstByteView(dup.data(), dup.size()), ArrayView<Nv30Mode>(modes, 8)) == 1);
}

void fallback_and_fifo() {
  Nv30Mode modes[4];
  CHECK(nv30_fallback_modes(ArrayView<Nv30Mode>(modes, 4)) == 3);
  CHECK(modes[0].timing.hdisplay == 640 && modes[0].timing.htotal == 800 && modes[0].timing.vtotal == 525 && modes[0].refresh_millihz == 59940);
  CHECK(modes[1].timing.hdisplay == 800 && !modes[1].timing.hsync_negative && modes[1].refresh_millihz == 60316);
  CHECK(modes[2].timing.hdisplay == 1024 && modes[2].timing.hsync_negative && modes[2].refresh_millihz == 60003);
  CHECK(nv30_fallback_modes(ArrayView<Nv30Mode>(modes, 1)) == 1);
  ev::NvEvoNv04Mode zero;
  CHECK(nv30_refresh_millihz(zero) == 0);

  const ev::NvEvoNv04Arb d = nv30_fifo_values(0x0140);
  CHECK(d.cr1b == 0x04 && d.cr20 == 0xc0 && d.cr47 == 0x00 && d.burst == 512 && d.lwm == 1536);
  for (uint16_t id : {uint16_t{0x0240}, uint16_t{0x0242}, uint16_t{0x03d0}, uint16_t{0x03d5}}) {
    const ev::NvEvoNv04Arb i = nv30_fifo_values(id);
    CHECK(i.cr1b == 0x80 && i.cr20 == 0x80 && i.cr47 == 0x04);
  }
  CHECK(nv30_fifo_values(0x0531).cr1b == 0x04);   // the C67/C68 parts take the discrete values (section 12)

  // PLL_COEFF_SELECT: Rankine adds 0x500, Curie bit 2 (and 0x500 on NV40 itself), head 0 0x200 | bit 28, head 1 0x800 | bit 29.
  CHECK(nv30_pll_select(nv30test::chip(0x34), 0x10000, 0) == (0x10000u | 0x500u | 0x200u | 1u << 28));
  CHECK(nv30_pll_select(nv30test::chip(0x40), 0, 1) == (4u | 0x500u | 0x800u | 1u << 29));
  CHECK(nv30_pll_select(nv30test::chip(0x43), 0, 0) == (4u | 0x200u | 1u << 28));
}

void panel_values() {
  Nv30PanelRequest q;
  q.mode = mode_1024();
  q.mode.hsync_negative = false;   // +h -v
  ev::NvEvoNv04HeadState s;
  s.fp_debug[0] = dispreg::kFpDebug0PowerDown | tvreg::kFpDebug0XScale | 0x4;
  s.fp_dither = 0x10;
  CHECK(nv30_panel_state(q, s) == Nv30Status::Ok);
  CHECK(s.fp_vert[0] == 767 && s.fp_vert[1] == 805 && s.fp_vert[2] == 800 && s.fp_vert[3] == 770 && s.fp_vert[4] == 776 && s.fp_vert[5] == 0 &&
        s.fp_vert[6] == 767);
  // The front porch (24) is below the VBIOS minimum (0x4b): crtc = hsync_start - porch - 1.
  CHECK(s.fp_horiz[0] == 1023 && s.fp_horiz[1] == 1343 && s.fp_horiz[2] == 1048u - 0x4bu - 1u && s.fp_horiz[3] == 1047 && s.fp_horiz[4] == 1183 &&
        s.fp_horiz[5] == 0 && s.fp_horiz[6] == 1023);
  CHECK(s.fp_tg_control == (dispreg::kFpTgDispenPos | dispreg::kFpTgReadProg | dispreg::kFpTgModeNative | dispreg::kFpTgHsyncPos));
  CHECK(s.fp_debug[0] == (0x4u | dispreg::kFpDebug0Tmds | tvreg::kFpDebug0XBilinear | tvreg::kFpDebug0YBilinear | tvreg::kFpDebug0XRound |
                          tvreg::kFpDebug0YRound));
  CHECK(s.fp_debug[1] == 0 && s.fp_debug[2] == 0 && s.fp_margin_color == 0 && s.fp_dither == 0x10);
  // A porch big enough keeps crtc = hdisplay; 12-bit, off-chip above 165 MHz, dual link, dither; no TMDS bit off chip.
  q.min_front_porch = 10;
  q.width_12bit = true;
  q.off_chip = true;
  q.dual_link = true;
  q.dither = true;
  q.mode.clock_khz = 170000;
  CHECK(nv30_panel_state(q, s) == Nv30Status::Ok);
  CHECK(s.fp_horiz[2] == 1024);
  CHECK((s.fp_tg_control & (dispreg::kFpTgWidth12 | dispreg::kFpTgOffChipHighClock | dispreg::kFpTgDualLink)) ==
        (dispreg::kFpTgWidth12 | dispreg::kFpTgOffChipHighClock | dispreg::kFpTgDualLink));
  CHECK((s.fp_debug[0] & dispreg::kFpDebug0Tmds) == 0);
  CHECK((s.fp_dither & 1u) && s.fp_dither_tables[0] == 0xe4e4e4e4u && s.fp_dither_tables[2] == 0xe4e4e4e4u && s.fp_dither_tables[3] == 0x44444444u &&
        s.fp_dither_tables[5] == 0x44444444u);
  // Refusals: sync out of order, a porch the sync start cannot hold.
  Nv30PanelRequest bad = q;
  bad.mode.htotal = bad.mode.hsync_end;
  CHECK(nv30_panel_state(bad, s) == Nv30Status::BadArgument);
  bad = q;
  bad.mode.hdisplay = 16;
  bad.mode.hsync_start = 20;
  bad.mode.hsync_end = 30;
  bad.mode.htotal = 40;
  bad.min_front_porch = 0x4b;
  CHECK(nv30_panel_state(bad, s) == Nv30Status::BadArgument);
}

void cursor_rule() {
  std::vector<uint32_t> in(64 * 64, 0), out(64 * 64, 0);
  in[0] = 0xff112233;   // opaque: kept
  in[1] = 0x00ffffff;   // transparent: colour to 0
  in[2] = 0x80ff8000;   // half: premultiplied, alpha + 1
  in[3] = 0x01ffffff;   // alpha 1 -> 2
  in[4] = 0xfe000000;   // alpha 254 -> 255
  CHECK(nv30_cursor_convert(ArrayView<const uint32_t>(in.data(), in.size()), ArrayView<uint32_t>(out.data(), out.size())) == Nv30Status::Ok);
  CHECK(out[0] == 0xff112233u && out[1] == 0 && out[3] == 0x02010101u && out[4] == 0xff000000u);
  CHECK(out[2] == (0x81u << 24 | 0x80u << 16 | 0x40u << 8 | 0u));
  CHECK(nv30_cursor_convert(ArrayView<const uint32_t>(in.data(), 100), ArrayView<uint32_t>(out.data(), out.size())) == Nv30Status::BadArgument);
  CHECK(nv30_cursor_convert(ArrayView<const uint32_t>(in.data(), in.size()), ArrayView<uint32_t>(out.data(), 10)) == Nv30Status::BadArgument);
}

void ddc_adapter() {
  FakeDdc bus;
  bus.edid = make_edid(true);
  Nv30DdcI2c adapter(bus);
  uint8_t offset = 0;
  uint8_t data[4] = {};
  hardware::II2cBus::Message two[2] = {{0x50, false, ByteView(&offset, 1)}, {0x50, true, ByteView(data, 4)}};
  CHECK(adapter.transfer(ArrayView<hardware::II2cBus::Message>(two, 2)) && data[1] == 0xff);
  hardware::II2cBus::Message read_only[1] = {{0x50, true, ByteView(data, 4)}};
  CHECK(!adapter.transfer(ArrayView<hardware::II2cBus::Message>(read_only, 1)));
  uint8_t segment = 1;
  hardware::II2cBus::Message three[3] = {{0x30, false, ByteView(&segment, 1)}, {0x50, false, ByteView(&offset, 1)}, {0x50, true, ByteView(data, 4)}};
  CHECK(!adapter.transfer(ArrayView<hardware::II2cBus::Message>(three, 3)));
  hardware::II2cBus::Message cross[2] = {{0x50, false, ByteView(&offset, 1)}, {0x51, true, ByteView(data, 4)}};
  CHECK(!adapter.transfer(ArrayView<hardware::II2cBus::Message>(cross, 2)));
  hardware::II2cBus::Message write_only[1] = {{0x50, false, ByteView(&offset, 1)}};
  CHECK(adapter.transfer(ArrayView<hardware::II2cBus::Message>(write_only, 1)));
}

// ---- The display on the model ----

uint8_t last_cr(const Board& b, int head, uint8_t index) { return b.bar0.cr(head, index); }

void init_and_detect() {
  Board b;
  b.ddc0.edid = make_edid(true);
  {
    Nv30DisplaySetup s;
    CHECK(b.display.init(s) == Nv30Status::BadArgument);
  }
  CHECK(b.init() == Nv30Status::Ok && b.display.initialized() && b.display.heads() == 2);
  CHECK(b.display.outputs().connector_count() == 3 && b.display.outputs().skipped() == 1);
  // DVI-I with a digital EDID: connected, the TMDS output.
  bool connected = false;
  uint32_t output = 99;
  CHECK(b.display.detect(0, &connected, &output) == Nv30Status::Ok && connected && output == 1);
  uint8_t buffer[512];
  CHECK(b.display.read_edid(0, ByteView(buffer, sizeof buffer)) == 256 && buffer[128] == 0x02);
  // An analog EDID on the same connector: the CRT output.
  b.ddc0.edid = make_edid(false);
  CHECK(b.display.detect(0, &connected, &output) == Nv30Status::Ok && connected && output == 0);
  // VGA without DDC: DAC load detection on OR C (offset 0x68).
  CHECK(b.display.detect(1, &connected, &output) == Nv30Status::Ok && !connected);
  b.load[1] = true;
  CHECK(b.display.detect(1, &connected, &output) == Nv30Status::Ok && connected && output == 2);
  // DVI-I with no EDID: the CRT by load (DAC 0).
  b.ddc0.edid.clear();
  CHECK(b.display.detect(0, &connected, &output) == Nv30Status::Ok && !connected);
  b.load[0] = true;
  CHECK(b.display.detect(0, &connected, &output) == Nv30Status::Ok && connected && output == 0);
  CHECK(b.display.detect(9, &connected, &output) == Nv30Status::BadArgument);
  CHECK(b.display.read_edid(9, ByteView(buffer, sizeof buffer)) == 0);
  b.display.fini();
  CHECK(!b.display.initialized());
  CHECK(b.display.detect(0, &connected, &output) == Nv30Status::BadArgument);
}

void analog_mode_set(uint8_t chipset) {
  Board b(chipset);
  CHECK(b.init() == Nv30Status::Ok);
  const Nv30Surface surface = surface_for(1024, 768, 0x10000);
  b.bar0.registers.poke(dispreg::kPllCoeffSelect, 0x00030000);
  b.bar0.registers.poke(dispreg::kDacClk + 0x68, 0x101);   // the other DAC on head 1, enabled
  b.bar0.registers.clear_log();
  CHECK(b.display.set_mode(1, 2, mode_1024(), surface) == Nv30Status::Ok);   // VGA (OR C) on head 1
  CHECK(b.display.head_active(1) && b.display.head_output(1) == 2);
  // FIFO (section 12): CR1B 4, CR20 0xc0, CR47 0; pitch 4096 -> CR13 = 512 & 0xff = 0, CR19 bits 7:5 = 2.
  CHECK(last_cr(b, 1, 0x1b) == 0x04 && last_cr(b, 1, 0x20) == 0xc0 && last_cr(b, 1, 0x47) == 0x00);
  CHECK(last_cr(b, 1, 0x13) == 0x00 && (last_cr(b, 1, 0x19) & 0xe0) == 0x40);
  CHECK((last_cr(b, 1, 0x28) & 0x83) == 0x03);   // 32 bpp, analog
  CHECK((last_cr(b, 1, 0x33) & 0x3b) == 0);
  CHECK(b.bar0.registers.peek(dispreg::kStart + 0x2000) == 0x10000);
  const uint32_t select = 0x00030000u | (chipset < 0x41 ? 0x500u : 0u) | (chipset >= 0x40 ? 4u : 0u) | 0x800u | 1u << 29;
  CHECK(b.bar0.registers.peek(dispreg::kPllCoeffSelect) == select);
  CHECK(!b.bios.vpll.empty() && b.bios.vpll.back().first == 1 && b.bios.vpll.back().second == 65000);
  // DACCLK of OR C: head 1, enabled; the other analog output stays (it was on head 1 too? no: OR A's DAC is untouched unless on head 1).
  CHECK((b.bar0.registers.peek(dispreg::kDacClk + 0x68) & 0x101) == 0x101);
  CHECK(b.bar0.registers.peek(dispreg::kTestControl + 0x68) == (chipset < 0x44 ? 0xf0000000u : 0x00100000u));
  CHECK(b.scripts.runs.empty());
  // The vblank interrupt is on and acknowledged by the commit.
  CHECK(b.bar0.registers.peek(nv04::intr_en(1)) == 1);
  // Now the CRT of OR A on head 1 as well: OR C's DAC, also on head 1, moves to head 0.
  CHECK(b.display.set_mode(1, 0, mode_1024(), surface) == Nv30Status::Ok);
  CHECK((b.bar0.registers.peek(dispreg::kDacClk) & 0x101) == 0x101);
  CHECK((b.bar0.registers.peek(dispreg::kDacClk + 0x68) & 0x101) == 0x001);
  // Panning within a bigger surface, then a refused pan.
  const Nv30Surface big = surface_for(2048, 1536, 0);
  CHECK(b.display.set_scanout(1, big, 16, 8) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(dispreg::kStart + 0x2000) == 8u * 8192u + 16u * 4u);
  CHECK(b.display.set_scanout(1, big, 2048, 0) == Nv30Status::BadArgument);
  CHECK(b.display.set_scanout(0, big, 0, 0) == Nv30Status::BadArgument);   // head 0 shows nothing
  // Palette: kept and written to PRMDIO of head 1.
  std::vector<uint8_t> ramp(768);
  for (int i = 0; i < 768; ++i) ramp[i] = static_cast<uint8_t>(255 - i / 3);
  b.bar0.registers.clear_log();
  CHECK(b.display.set_palette(1, ArrayView<const uint8_t>(ramp.data(), ramp.size())) == Nv30Status::Ok);
  const auto data = b.bar0.registers.writes_to(nv04::kPaletteData + 0x2000);
  CHECK(data.size() == 768 && data[0] == 255 && data[767] == 0);
  CHECK(b.display.set_palette(1, ArrayView<const uint8_t>(ramp.data(), 10)) == Nv30Status::BadArgument);
  // DPMS: VGA syncs; analog has no panel timing generator writes.
  b.bar0.registers.clear_log();
  CHECK(b.display.set_dpms(1, Nv30Dpms::Suspend) == Nv30Status::Ok);
  CHECK((last_cr(b, 1, 0x1a) & 0xc0) == 0x40);
  CHECK(b.bar0.registers.writes_to(dispreg::kFpTgControl + 0x2000).empty());
  CHECK(b.display.set_dpms(1, Nv30Dpms::On) == Nv30Status::Ok && (last_cr(b, 1, 0x1a) & 0xc0) == 0);
  CHECK(b.display.disable(1) == Nv30Status::Ok && !b.display.head_active(1));
  CHECK(b.display.set_dpms(1, Nv30Dpms::Off) == Nv30Status::BadArgument);
}

void tmds_mode_set() {
  Board b(0x43);
  b.bar0.registers.poke(dispreg::kPextdevBoot0, dispreg::kStrapFp12Bit);
  CHECK(b.init() == Nv30Status::Ok);
  ev::NvEvoNv04Mode m = mode_1024();
  m.hsync_negative = m.vsync_negative = false;
  b.bar0.registers.clear_log();
  CHECK(b.display.set_mode(1, 1, m, surface_for(1024, 768)) == Nv30Status::Ok);   // TMDS of OR A on head 1: the other head
  // TMDS routing: DATA = 0x88 then CONTROL = 0x04, in head 0's block (OR A).
  CHECK(b.bar0.registers.wrote_in_order({{dispreg::kTmdsData, 0x88}, {dispreg::kTmdsControl, 0x04}}));
  CHECK(b.bar0.registers.writes_to(dispreg::kTmdsData + 8).empty());   // single link
  // The flat-panel registers in head 1's RAMDAC block.
  CHECK(b.bar0.registers.peek(dispreg::kFpTgControl + 0x2000) ==
        (dispreg::kFpTgDispenPos | dispreg::kFpTgReadProg | dispreg::kFpTgModeNative | dispreg::kFpTgHsyncPos | dispreg::kFpTgVsyncPos |
         dispreg::kFpTgWidth12));
  CHECK(b.bar0.registers.peek(nv04::kFpVertFirst + 0x2000) == 767 && b.bar0.registers.peek(nv04::kFpHorizFirst + 0x2000 + 4) == 1343);
  CHECK((last_cr(b, 1, 0x33) & 1) == 1 && last_cr(b, 1, 0x3b) == 0x88 && (last_cr(b, 1, 0x28) & 0x80) == 0x80);
  CHECK(b.scripts.runs.size() == 1 && b.scripts.runs[0].kind == 't' && b.scripts.runs[0].head == 1 && b.scripts.runs[0].khz == 65000);
  CHECK(b.bar0.registers.peek(dispreg::kTestControl) == 0xf0000000u);
  // DPMS: the timing generator all disabled with a 50 ms wait, the stored value back on.
  const uint64_t before = b.time.now_us();
  CHECK(b.display.set_dpms(1, Nv30Dpms::Off) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(dispreg::kFpTgControl + 0x2000) == dispreg::kFpTgDisabled && b.time.now_us() - before >= kNv30PanelOffSettleUs);
  CHECK(b.display.set_dpms(1, Nv30Dpms::On) == Nv30Status::Ok);
  CHECK((b.bar0.registers.peek(dispreg::kFpTgControl + 0x2000) & dispreg::kFpTgModeMask) == dispreg::kFpTgModeNative);
  // Above 165 MHz on chip: refused without dual link in the DCB, then routed on both links with it.
  ev::NvEvoNv04Mode fast = m;
  fast.clock_khz = 170000;
  CHECK(b.display.set_mode(0, 1, fast, surface_for(1024, 768)) == Nv30Status::BadArgument);
  Board d(0x43);
  d.outputs[1].dual_link = true;
  CHECK(d.init() == Nv30Status::Ok);
  d.bar0.registers.clear_log();
  CHECK(d.display.set_mode(0, 1, fast, surface_for(1024, 768)) == Nv30Status::Ok);
  CHECK(d.bar0.registers.wrote_in_order({{dispreg::kTmdsData, 0x80}, {dispreg::kTmdsControl, 0x04}, {dispreg::kTmdsData + 8, 0x88},
                                         {dispreg::kTmdsControl + 8, 0x04}}));
  CHECK((d.bar0.registers.peek(dispreg::kFpTgControl) & dispreg::kFpTgDualLink) == dispreg::kFpTgDualLink);
  // A failing script leaves the head blanked and not active.
  d.scripts.answer = Nv30Status::NoDevice;
  CHECK(d.display.set_mode(0, 1, m, surface_for(1024, 768)) == Nv30Status::NoDevice && !d.display.head_active(0));
}

void off_chip_and_lvds() {
  // An off-chip SiI 164 at 0x38 on the primary bus; an LVDS panel with 18-bit colour on head 0.
  Board b(0x31, 0x0311,
          {dcb(0, vb::kDcbOutputTmds, 0, 0x1, 0x3, 0, 1), dcb(1, vb::kDcbOutputLvds, 1, 0x4, 0x1, 0xf)});
  b.primary.add_sil164(0x38);
  b.scripts.has_panel = true;
  b.scripts.panel.bpp24 = false;
  CHECK(b.init() == Nv30Status::Ok);
  ev::NvEvoNv04Mode m = mode_1024();
  b.bar0.registers.clear_log();
  CHECK(b.display.set_mode(0, 0, m, surface_for(1024, 768)) == Nv30Status::Ok);
  CHECK(b.bar0.registers.writes_to(dispreg::kTmdsData).empty());   // no on-chip transmitter routing
  CHECK(last_cr(b, 0, 0x9f) == 0x11);                               // off-chip encoder (section 12)
  const auto sil = b.primary.writes(0x38);
  bool control0 = false;
  for (const auto& w : sil) control0 |= w.first == 0x08;
  CHECK(control0);
  // Without the transmitter: NoDevice.
  b.primary.devices.clear();
  CHECK(b.display.set_mode(0, 0, m, surface_for(1024, 768)) == Nv30Status::NoDevice);
  // LVDS on head 0: panel-on script, dithering for the 18-bit panel, the LVDS type; head 1 is not allowed for it.
  b.scripts.runs.clear();
  CHECK(b.display.set_mode(1, 1, m, surface_for(1024, 768)) == Nv30Status::BadArgument);
  CHECK(b.display.set_mode(0, 1, m, surface_for(1024, 768)) == Nv30Status::Ok);
  CHECK(!b.scripts.runs.empty() && b.scripts.runs.back().kind == 'l' && b.scripts.runs.back().op == static_cast<int>(vb::NvVbiosLvdsOp::PanelOn));
  CHECK((b.bar0.registers.peek(nv04::kFpDither) & 1u) == 1u && b.bar0.registers.peek(nv04::kFpDitherTables) == 0xe4e4e4e4u);
  CHECK(last_cr(b, 0, 0x3b) == 0x11);
  // The on-chip LVDS transmitter of OR C sits in head 1's block, driving head 0: 0x88 | 1.
  CHECK(b.bar0.registers.wrote_in_order({{dispreg::kTmdsData + 0x2000, 0x89}, {dispreg::kTmdsControl + 0x2000, 0x04}}));
  CHECK(b.display.disable(0) == Nv30Status::Ok);
  CHECK(b.scripts.runs.back().op == static_cast<int>(vb::NvVbiosLvdsOp::PanelOff));
}

void refusals() {
  Board b(0x43);
  CHECK(b.init() == Nv30Status::Ok);
  const ev::NvEvoNv04Mode m = mode_1024();
  CHECK(b.display.set_mode(2, 0, m, surface_for(1024, 768)) == Nv30Status::BadArgument);   // no head 2
  CHECK(b.display.set_mode(0, 9, m, surface_for(1024, 768)) == Nv30Status::BadArgument);   // no output 9
  CHECK(b.display.set_mode(0, 3, m, surface_for(1024, 768)) == Nv30Status::BadArgument);   // TV: 60 Hz is not PAL's field rate
  Nv30Surface s = surface_for(1024, 768);
  s.pitch = 4100;   // not a multiple of 64
  CHECK(b.display.set_mode(0, 0, m, s) == Nv30Status::BadArgument);
  s = surface_for(1024, 768);
  s.pitch = 2048;   // narrower than a line
  CHECK(b.display.set_mode(0, 0, m, s) == Nv30Status::BadArgument);
  s = surface_for(1024, 768, static_cast<uint32_t>(Board::kVram - 4096));
  CHECK(b.display.set_mode(0, 0, m, s) == Nv30Status::BadArgument);   // outside VRAM
  s = surface_for(1024, 768);
  s.depth = 32;
  CHECK(b.display.set_mode(0, 0, m, s) == Nv30Status::BadArgument);
  s = surface_for(1024, 768, 2);
  CHECK(b.display.set_mode(0, 0, m, s) == Nv30Status::BadArgument);   // misaligned
  CHECK(b.display.set_mode(0, 0, m, surface_for(800, 600)) == Nv30Status::BadArgument);   // smaller than the mode
  ev::NvEvoNv04Mode zero = m;
  zero.clock_khz = 0;
  CHECK(b.display.set_mode(0, 0, zero, surface_for(1024, 768)) == Nv30Status::BadArgument);
  // CRT clock limit of the DCB.
  Board c(0x43);
  c.outputs[0].crt_max_khz = 50000;
  CHECK(c.init() == Nv30Status::Ok);
  CHECK(c.display.set_mode(0, 0, m, surface_for(1024, 768)) == Nv30Status::BadArgument);
  // The VPLL cannot be reached.
  b.bios.vpll_answer = ev::NvEvoStatus::BadArgument;
  CHECK(b.display.set_mode(0, 0, m, surface_for(1024, 768)) == Nv30Status::BadArgument && !b.display.head_active(0));
  // A device that fell off the bus.
  b.bios.vpll_answer = ev::NvEvoStatus::Ok;
  b.bar0.set_dead(true);
  CHECK(b.display.set_mode(0, 0, m, surface_for(1024, 768)) == Nv30Status::NoDevice);
  b.bar0.set_dead(false);
  // The C51-class IGP's FIFO values.
  Board igp(0x4e, 0x0240, {dcb(0, vb::kDcbOutputAnalog, 0, 1, 3, 0xf)});
  CHECK(igp.init() == Nv30Status::Ok);
  CHECK(igp.display.set_mode(0, 0, m, surface_for(1024, 768)) == Nv30Status::Ok);
  CHECK(last_cr(igp, 0, 0x1b) == 0x80 && last_cr(igp, 0, 0x20) == 0x80 && last_cr(igp, 0, 0x47) == 0x04);
}

void cursor_on_model() {
  Board b(0x43);
  CHECK(b.init() == Nv30Status::Ok);
  CHECK(b.display.set_mode(0, 0, mode_1024(), surface_for(1024, 768)) == Nv30Status::Ok);
  std::vector<uint32_t> image(64 * 64, 0x80ffffff), memory(64 * 64, 0);
  const uint32_t offset = 0x00fc0000;
  CHECK(b.display.set_cursor(0, ArrayView<const uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(memory.data(), memory.size()), offset) ==
        Nv30Status::Ok);
  CHECK(memory[0] == 0x81808080u);
  CHECK(last_cr(b, 0, 0x30) == (0x80u | ((offset >> 17) & 0x7fu)) && (last_cr(b, 0, 0x31) & 0xfc) == (((offset >> 11) & 0x3fu) << 2) &&
        (last_cr(b, 0, 0x31) & 1) == 1 && last_cr(b, 0, 0x2f) == (offset >> 24));
  CHECK(b.display.set_cursor(0, ArrayView<const uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(memory.data(), memory.size()), 0x100) ==
        Nv30Status::BadArgument);
  CHECK(b.display.set_cursor(0, ArrayView<const uint32_t>(image.data(), image.size()), ArrayView<uint32_t>(memory.data(), memory.size()),
                             static_cast<uint32_t>(Board::kVram)) == Nv30Status::BadArgument);
  CHECK(b.display.move_cursor(0, -5, 20) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(nv04::kCursorPosition) == (20u << 16 | 0xfffbu));
  CHECK(b.display.show_cursor(0, false) == Nv30Status::Ok && (last_cr(b, 0, 0x31) & 1) == 0);
  CHECK(b.display.move_cursor(3, 0, 0) == Nv30Status::BadArgument);
}

void flips() {
  Board b(0x43);
  CHECK(b.init() == Nv30Status::Ok);
  FakeFlipChannel channel;
  uint32_t seq = 0;
  CHECK(b.display.queue_flip(0, 0, &seq) == Nv30Status::BadArgument);   // no mode yet
  CHECK(b.display.set_mode(0, 0, mode_1024(), surface_for(1024, 768)) == Nv30Status::Ok);
  CHECK(b.display.queue_flip(0, 0x400000, &seq) == Nv30Status::NoDevice);   // no channel
  CHECK(b.display.attach_channel(nullptr) == Nv30Status::BadArgument);
  CHECK(b.display.attach_channel(&channel) == Nv30Status::Ok);
  CHECK(channel.methods.size() == 1 && channel.methods[0].sub == kNv30SubchannelBlit && channel.methods[0].method == 0x0120 &&
        channel.methods[0].data == std::vector<uint32_t>({0, 1, 2}) && channel.kicks == 1);
  CHECK(b.display.attach_channel(&channel) == Nv30Status::Ok && channel.methods.size() == 1);   // once per channel
  channel.methods.clear();
  CHECK(b.display.queue_flip(0, 0x400000, &seq) == Nv30Status::Ok && seq == 1);
  CHECK(channel.reserved == 10 && channel.methods.size() == 5);
  CHECK(channel.methods[0].method == 0x012c && channel.methods[1].method == 0x0134 && channel.methods[1].data[0] == 0 &&
        channel.methods[2].method == 0x0100 && channel.methods[3].method == 0x0130 && channel.methods[4].sub == kNv30SubchannelSoftware &&
        channel.methods[4].method == kNv30MethodPageFlip);
  CHECK(b.display.queue_flip(0, 0x800000, &seq) == Nv30Status::Ok && seq == 2);
  // A vblank before PAGE_FLIP arrived completes nothing; PAGE_FLIP writes START of the oldest flip; its head's vblank completes it.
  b.display.vblank(0);
  CHECK(b.display.completed_flips(0) == 0 && b.display.vblanks(0) == 1);
  b.display.page_flips(1);
  CHECK(b.bar0.registers.peek(dispreg::kStart) == 0x400000);
  b.display.vblank(1);
  CHECK(b.display.completed_flips(0) == 0);
  b.display.vblank(0);
  CHECK(b.display.completed_flips(0) == 1);
  b.display.page_flips(3);   // one queued flip left; stray methods are ignored
  CHECK(b.bar0.registers.peek(dispreg::kStart) == 0x800000);
  b.display.vblank(0);
  CHECK(b.display.completed_flips(0) == 2);
  // The queue fills up; a reservation that times out queues nothing.
  for (uint32_t i = 0; i < Nv30Display::kFlipQueue; ++i) CHECK(b.display.queue_flip(0, 0, &seq) == Nv30Status::Ok);
  CHECK(b.display.queue_flip(0, 0, &seq) == Nv30Status::Busy);
  b.display.page_flips(Nv30Display::kFlipQueue);
  b.display.vblank(0);
  CHECK(b.display.completed_flips(0) == seq);
  channel.reserve_answer = Nv30Status::Timeout;
  CHECK(b.display.queue_flip(0, 0, &seq) == Nv30Status::Timeout);
  CHECK(b.display.queue_flip(0, static_cast<uint32_t>(Board::kVram), &seq) == Nv30Status::BadArgument);
  CHECK(b.display.queue_flip(0, 2, &seq) == Nv30Status::BadArgument);
  b.display.detach_channel();
  CHECK(b.display.queue_flip(0, 0, &seq) == Nv30Status::NoDevice);
}

// ---- The display device ----

// ---- TV outputs (I2) ----

uint32_t ptv_index_writes(const Board& b, uint32_t index) {
  uint32_t n = 0;
  for (uint64_t v : b.bar0.registers.writes_to(tvreg::kPtvIndex)) n += v == index;
  return n;
}

void integrated_sd_tv() {
  Board b(0x43);
  b.bar0.registers.poke(tvreg::kPtv208, 0x1234);   // the VBIOS's PTV state, given back at fini
  CHECK(b.init() == Nv30Status::Ok);
  // The modes: PAL's eight SD CRTC modes; none for a non-TV output.
  Nv30Mode modes[16];
  const uint32_t n = b.display.tv_modes(3, ArrayView<Nv30Mode>(modes, 16));
  CHECK(n == kNv30TvSdModes);
  for (uint32_t i = 0; i < n; ++i) CHECK(nv30_tv_check_mode(Nv30TvStandard::Pal, modes[i].timing) == Nv30Status::Ok);
  CHECK(b.display.tv_modes(0, ArrayView<Nv30Mode>(modes, 16)) == 0 && b.display.tv_modes(3, ArrayView<Nv30Mode>(modes, 2)) == 2);
  // Settings out of range are refused and leave the old ones.
  Nv30TvSettings t;
  t.overscan = 101;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::BadArgument);
  t = Nv30TvSettings{};
  t.ch7006.scale = 3;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::BadArgument);
  t = Nv30TvSettings{};
  t.connector = Nv30TvConnector::SVideo;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::Ok && b.display.tv_settings().connector == Nv30TvConnector::SVideo);

  // The mode set of a PAL mode on head 0 (the TV of OR A).
  const ev::NvEvoNv04Mode crtc = modes[3].timing;
  b.bar0.registers.poke(tvreg::kDacClk, 0x00000100);   // DAC A left on head 1 by the VBIOS
  b.bar0.registers.clear_log();
  b.bios.vpll.clear();
  CHECK(b.display.set_mode(0, 3, crtc, surface_for(crtc.hdisplay, crtc.vdisplay)) == Nv30Status::Ok);
  CHECK(b.display.head_active(0) && b.display.head_output(0) == 3);
  // 90 MHz pixel clock, the head state of step 3, CR28 bit 7, the flat-panel generator off.
  CHECK(!b.bios.vpll.empty() && b.bios.vpll.back().first == 0 && b.bios.vpll.back().second == kNv30TvSdClockKhz);
  CHECK(b.bar0.registers.peek(tvreg::kTvSetup) == 1 && b.bar0.registers.peek(tvreg::k630) == 2);
  CHECK(last_cr(b, 0, 0x53) == 0x40 && last_cr(b, 0, 0x54) == 0 && (last_cr(b, 0, 0x28) & 0x80) == 0x80 && (last_cr(b, 0, 0x33) & 0x3b) == 0);
  CHECK(b.bar0.registers.peek(tvreg::kFpTgControl) == tvreg::kFpTgDisabled);
  // DACCLK: PTV path (bits 5:4 = 1), enabled, the Curie TV bits; the head bit as it was (the TV path does not use it for SD).
  const uint32_t dacclk = static_cast<uint32_t>(b.bar0.registers.peek(tvreg::kDacClk));
  CHECK((dacclk & 0x31u) == 0x11u && (dacclk & (0x1au << 16)) == (0x1au << 16));
  // PTV: S-Video pins, PAL's 576 lines, the encoder register 0x3e pulse, the output on (DPMS on), TEST_CONTROL of DAC A.
  CHECK(b.bar0.registers.peek(tvreg::kPtv204) == 0x11012 && b.bar0.registers.peek(tvreg::kPtv508) == 0x1200000);
  CHECK(b.bar0.registers.wrote_in_order({{tvreg::kPtvIndex, 0x3e}, {tvreg::kPtvData, 1}, {tvreg::kPtvIndex, 0x3e}, {tvreg::kPtvData, 0}}));
  CHECK(ptv_index_writes(b, 0x3f) == 1);   // all 64 encoder registers loaded once
  CHECK((b.bar0.registers.peek(tvreg::kPtv200) & 0xfffffffeu) == 0x13111100u && (b.bar0.registers.peek(tvreg::kPtv200) & 1u) == 1u);
  CHECK(b.bar0.registers.peek(tvreg::kTestControl) == 0xf0000000u);
  CHECK(b.scripts.runs.empty());
  // The encoder off before the state load: 0xd200 bit 0 cleared first.
  {
    const auto d200 = b.bar0.registers.writes_to(tvreg::kPtv200);
    CHECK(d200.size() >= 2 && (d200.front() & 1u) == 0 && (d200.back() & 1u) == 1);
  }
  // A VGA monitor cannot take DAC A on the other head while the TV has it; the other DAC can.
  CHECK(b.display.set_mode(1, 0, mode_1024(), surface_for(1024, 768)) == Nv30Status::Busy && !b.display.head_active(1));
  CHECK(b.display.set_mode(1, 2, mode_1024(), surface_for(1024, 768)) == Nv30Status::Ok);
  // DPMS: the encoder output off and on, the panel generator stays off (SD), DACCLK bit 0 follows.
  CHECK(b.display.set_dpms(0, Nv30Dpms::Off) == Nv30Status::Ok);
  CHECK((b.bar0.registers.peek(tvreg::kPtv200) & 1u) == 0 && (b.bar0.registers.peek(tvreg::kDacClk) & 1u) == 0);
  CHECK(b.display.set_dpms(0, Nv30Dpms::On) == Nv30Status::Ok);
  CHECK((b.bar0.registers.peek(tvreg::kPtv200) & 1u) == 1 && (b.bar0.registers.peek(tvreg::kDacClk) & 1u) == 1);
  CHECK(b.bar0.registers.peek(tvreg::kFpTgControl) == tvreg::kFpTgDisabled);
  // While the TV is shown on head 0, the VGA on DAC A of head 1 stays refused; after disable it is allowed.
  CHECK(b.display.disable(1) == Nv30Status::Ok);
  CHECK(b.display.set_mode(1, 0, mode_1024(), surface_for(1024, 768)) == Nv30Status::Busy);
  CHECK(b.display.disable(0) == Nv30Status::Ok && !b.display.head_active(0) && (b.bar0.registers.peek(tvreg::kPtv200) & 1u) == 0);
  CHECK(b.display.set_mode(1, 0, mode_1024(), surface_for(1024, 768)) == Nv30Status::Ok);
  // ... and now the TV is refused on head 0 while DAC A shows VGA.
  CHECK(b.display.set_mode(0, 3, crtc, surface_for(crtc.hdisplay, crtc.vdisplay)) == Nv30Status::Busy);
  CHECK(b.display.disable(1) == Nv30Status::Ok);
  // Modes PAL refuses: 60 Hz, an interlaced CRTC, above 70 MHz; NTSC takes the 60 Hz list.
  ev::NvEvoNv04Mode bad = crtc;
  bad.interlaced = true;
  CHECK(b.display.set_mode(0, 3, bad, surface_for(crtc.hdisplay, crtc.vdisplay)) == Nv30Status::BadArgument);
  t.standard = Nv30TvStandard::NtscM;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::Ok);
  CHECK(b.display.set_mode(0, 3, crtc, surface_for(crtc.hdisplay, crtc.vdisplay)) == Nv30Status::BadArgument);   // a 50 Hz mode
  CHECK(b.display.tv_modes(3, ArrayView<Nv30Mode>(modes, 16)) == kNv30TvSdModes);
  CHECK(b.display.set_mode(0, 3, modes[3].timing, surface_for(modes[3].timing.hdisplay, modes[3].timing.vdisplay)) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(tvreg::kPtv508) == 0xf00000 && b.bar0.registers.peek(tvreg::kPtv600 + 0x14) == 0x13);
  // A component connector on a standard without component output.
  t.connector = Nv30TvConnector::Component;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::Ok);
  CHECK(b.display.set_mode(0, 3, modes[3].timing, surface_for(modes[3].timing.hdisplay, modes[3].timing.vdisplay)) == Nv30Status::BadArgument);
  CHECK(b.display.head_active(0));   // refused before anything was written: the NTSC mode stays
  // fini gives PTV back as the VBIOS left it.
  b.display.fini();
  CHECK(b.bar0.registers.peek(tvreg::kPtv208) == 0x1234);
}

void integrated_ctv_tv() {
  // NV43: hd720p on head 0 through the TV of OR A, while the idle on-chip TMDS of OR A is still bound to head 0.
  Board b(0x43);
  CHECK(b.init() == Nv30Status::Ok);
  Nv30TvSettings t;
  t.standard = Nv30TvStandard::Hd720p;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::Ok);
  Nv30Mode modes[4];
  CHECK(b.display.tv_modes(3, ArrayView<Nv30Mode>(modes, 4)) == 1 && modes[0].preferred && modes[0].timing.hdisplay == 1280 &&
        modes[0].timing.vdisplay == 720 && modes[0].timing.clock_khz == 74250);
  CHECK(b.display.tv_modes(3, ArrayView<Nv30Mode>()) == 0);
  b.bar0.registers.poke(dispreg::kTmdsData, dispreg::kTmdsOwnHead);   // the transmitter of block 0 takes head 0's pixels
  b.bar0.registers.clear_log();
  b.bios.vpll.clear();
  const ev::NvEvoNv04Mode out = modes[0].timing;
  CHECK(b.display.set_mode(0, 3, out, surface_for(1280, 720)) == Nv30Status::Ok);
  CHECK(!b.bios.vpll.empty() && b.bios.vpll.back().second == 74250);
  // The idle TMDS moved to head 1: read with the read bit, then 0x88 written to register 4.
  CHECK(b.bar0.registers.wrote_in_order({{dispreg::kTmdsControl, dispreg::kTmdsRouting | dispreg::kTmdsReadBit},
                                         {dispreg::kTmdsData, dispreg::kTmdsOtherHead}, {dispreg::kTmdsControl, dispreg::kTmdsRouting}}));
  // DACCLK: the CTV path (bits 5:4 = 2), head 0, enabled.
  const uint32_t dacclk = static_cast<uint32_t>(b.bar0.registers.peek(tvreg::kDacClk));
  CHECK((dacclk & 0x131u) == 0x21u);
  // CR33 bit 0 and bit 3 (head 0); CR28 bit 7; the 38 CTV words of head 0; the flat-panel generator running the output timing.
  CHECK((last_cr(b, 0, 0x33) & 0x09) == 0x09 && (last_cr(b, 0, 0x28) & 0x80) == 0x80);
  CHECK(b.bar0.registers.writes_to(tvreg::kCtv + 4u * (kNv30CtvWords - 1u)).size() == 1);
  const uint32_t tg = static_cast<uint32_t>(b.bar0.registers.peek(tvreg::kFpTgControl));
  CHECK((tg & (tvreg::kFpTgDispenPos | tvreg::kFpTgReadProg | tvreg::kFpTgWidth12)) ==
        (tvreg::kFpTgDispenPos | tvreg::kFpTgReadProg | tvreg::kFpTgWidth12));
  CHECK(b.bar0.registers.peek(nv04::kFpHorizFirst) == 1279);   // display end hdisplay - 1
  CHECK(b.bar0.registers.peek(tvreg::kTestControl) == 0xf0000000u);
  // DPMS off switches the CTV timing generator off, on restores it.
  CHECK(b.display.set_dpms(0, Nv30Dpms::Off) == Nv30Status::Ok && b.bar0.registers.peek(tvreg::kFpTgControl) == tvreg::kFpTgDisabled);
  CHECK(b.display.set_dpms(0, Nv30Dpms::On) == Nv30Status::Ok && b.bar0.registers.peek(tvreg::kFpTgControl) == tg);
  // A transmitter bound to the other head stays where it is; one in use on the other head is not touched.
  b.bar0.registers.poke(dispreg::kTmdsData, dispreg::kTmdsOtherHead);
  b.bar0.registers.clear_log();
  CHECK(b.display.set_mode(0, 3, out, surface_for(1280, 720)) == Nv30Status::Ok);
  CHECK(b.bar0.registers.writes_to(dispreg::kTmdsControl).size() == 1);   // only the read
  // A CRTC mode larger than the output mode, double scan, and a progressive mode on hd1080i are refused.
  ev::NvEvoNv04Mode big = out;
  big.hdisplay = 1920;
  CHECK(b.display.set_mode(0, 3, big, surface_for(1920, 720)) == Nv30Status::BadArgument);
  t.standard = Nv30TvStandard::Hd1080i;
  CHECK(b.display.set_tv_settings(t) == Nv30Status::Ok);
  CHECK(b.display.set_mode(0, 3, out, surface_for(1280, 720)) == Nv30Status::BadArgument);
  CHECK(b.display.tv_modes(3, ArrayView<Nv30Mode>(modes, 4)) == 1 && modes[0].timing.interlaced);
  // A PTV block that reads all-ones: the integrated TV has no encoder.
  Board dead(0x43);
  dead.bar0.registers.poke(tvreg::kPtv200, 0xffffffffu);
  CHECK(dead.init() == Nv30Status::Ok);
  Nv30Mode sd[8];
  CHECK(dead.display.tv_modes(3, ArrayView<Nv30Mode>(sd, 8)) == kNv30TvSdModes);
  CHECK(dead.display.set_mode(0, 3, sd[3].timing, surface_for(sd[3].timing.hdisplay, sd[3].timing.vdisplay)) == Nv30Status::NoDevice);
  CHECK(!dead.display.head_active(0));
}

void external_tv() {
  // NV31 with a VGA (OR A) and an external TV encoder on CCB bus 2 (DCB location 1).
  Board b(0x31, 0x0311, {dcb(0, vb::kDcbOutputAnalog, 0, 0x1, 0x3, 0), dcb(1, vb::kDcbOutputTv, 1, 0x2, 0x3, 2, 1)});
  nv30test::FakeI2cBus tvbus;
  tvbus.add_ch7006(0x2a);
  tvbus.devices[0x75].regs[0x08] = 0x5a;   // a VBIOS value, given back at fini
  b.buses.i2cs[2] = &tvbus;
  CHECK(b.init() == Nv30Status::Ok);
  // Detection through the encoder's sense: CVBS loaded (Y and C unloaded) is composite.
  tvbus.devices[0x75].unloaded = 0x0c;
  bool connected = false;
  uint32_t output = 99;
  CHECK(b.display.detect(1, &connected, &output) == Nv30Status::Ok && connected && output == 1);
  // The modes of PAL at the default scale; each is accepted, a VESA mode is not.
  Nv30Mode modes[32];
  const uint32_t n = b.display.tv_modes(1, ArrayView<Nv30Mode>(modes, 32));
  CHECK(n > 0);
  uint32_t offered = 0;
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList) offered += nv30_ch7006_mode_offered(row, Nv30Ch7006Norm::Pal, 1);
  CHECK(n == offered);
  CHECK(b.display.set_mode(0, 1, mode_1024(), surface_for(1024, 768)) == Nv30Status::BadArgument);
  ev::NvEvoNv04Mode moved = modes[0].timing;
  moved.hsync_start += 8;
  moved.hsync_end += 8;
  CHECK(b.display.set_mode(0, 1, moved, surface_for(moved.hdisplay, moved.vdisplay)) == Nv30Status::BadArgument);   // sync elsewhere
  ev::NvEvoNv04Mode flipped = modes[0].timing;
  flipped.hsync_negative = !flipped.hsync_negative;
  CHECK(b.display.set_mode(0, 1, flipped, surface_for(flipped.hdisplay, flipped.vdisplay)) == Nv30Status::BadArgument);   // polarity

  const ev::NvEvoNv04Mode m = modes[0].timing;
  b.bar0.registers.poke(tvreg::kPllCoeffSelect, 0x000c0000);   // head 1's TV clock selects, left by the VBIOS
  b.bar0.registers.clear_log();
  tvbus.log.clear();
  CHECK(b.display.set_mode(0, 1, m, surface_for(m.hdisplay, m.vdisplay)) == Nv30Status::Ok);
  CHECK(b.display.head_active(0) && b.display.head_output(0) == 1);
  // The head bound to the TV (CR49 bit 4 on head 0, off on head 1), TV_SETUP 0, the TV timing registers, CR28 bit 7.
  CHECK((last_cr(b, 0, 0x49) & 0x10) == 0x10 && (last_cr(b, 1, 0x49) & 0x10) == 0);
  CHECK(b.bar0.registers.peek(tvreg::kTvSetup) == 0 && b.bar0.registers.peek(tvreg::kTvHtotal) == m.htotal &&
        b.bar0.registers.peek(tvreg::kTvVtotal) == m.vtotal && b.bar0.registers.peek(tvreg::kTvHsyncDelay2) == 64);
  CHECK((last_cr(b, 0, 0x28) & 0x80) == 0x80);
  // Step 3: head 0's TV clock selects (bits 17:16 = 3, 19:18 cleared) and CR1A bit 7.
  CHECK((b.bar0.registers.peek(tvreg::kPllCoeffSelect) & 0xf0000u) == 0x30000u && (last_cr(b, 0, 0x1a) & 0x80) == 0x80);
  // The encoder: DISPMODE of the mode, and the power register last, on for composite.
  const auto w = tvbus.writes(0x75);
  CHECK(!w.empty() && w.back().first == ch7006::kPower && w.back().second == nv30_ch7006_power(true, Nv30TvConnector::Composite, 0x2a));
  bool dispmode = false;
  for (const auto& x : w) dispmode |= x.first == ch7006::kDispMode;
  CHECK(dispmode);
  // DPMS off: the encoder powered down and the clock selects cleared; on: both back.
  tvbus.log.clear();
  CHECK(b.display.set_dpms(0, Nv30Dpms::Off) == Nv30Status::Ok);
  CHECK((b.bar0.registers.peek(tvreg::kPllCoeffSelect) & 0xf0000u) == 0 &&
        tvbus.writes(0x75).back().second == nv30_ch7006_power(false, Nv30TvConnector::Composite, 0x2a));
  CHECK(b.display.set_dpms(0, Nv30Dpms::On) == Nv30Status::Ok);
  CHECK((b.bar0.registers.peek(tvreg::kPllCoeffSelect) & 0xf0000u) == 0x30000u &&
        tvbus.writes(0x75).back().second == nv30_ch7006_power(true, Nv30TvConnector::Composite, 0x2a));
  // A bus failure during the encoder's mode set leaves the head blanked and inactive.
  tvbus.fail_after = 3;
  CHECK(b.display.set_mode(0, 1, m, surface_for(m.hdisplay, m.vdisplay)) != Nv30Status::Ok && !b.display.head_active(0));
  CHECK((b.bar0.registers.peek(tvreg::kPllCoeffSelect) & 0xf0000u) == 0);
  tvbus.fail_after = -1;
  CHECK(b.display.set_mode(0, 1, m, surface_for(m.hdisplay, m.vdisplay)) == Nv30Status::Ok);
  // fini: the encoder gets the VBIOS registers back.
  tvbus.log.clear();
  b.display.fini();
  bool restored = false;
  for (const auto& x : tvbus.writes(0x75)) restored |= x.first == 0x08 && x.second == 0x5a;
  CHECK(restored);

  // No CH7006 answering: no modes, not connected, NoDevice for a mode set.
  Board none(0x31, 0x0311, {dcb(0, vb::kDcbOutputTv, 0, 0x2, 0x3, 2, 1)});
  nv30test::FakeI2cBus empty;
  none.buses.i2cs[2] = &empty;
  CHECK(none.init() == Nv30Status::Ok);
  CHECK(none.display.tv_modes(0, ArrayView<Nv30Mode>(modes, 32)) == 0);
  CHECK(none.display.detect(0, &connected, &output) == Nv30Status::Ok && !connected);
  CHECK(none.display.set_mode(0, 0, m, surface_for(m.hdisplay, m.vdisplay)) == Nv30Status::NoDevice);

  // The display device lights a TV connector with the norm's modes.
  Board d(0x31, 0x0311, {dcb(0, vb::kDcbOutputTv, 0, 0x2, 0x3, 2, 1)});
  nv30test::FakeI2cBus devbus;
  devbus.add_ch7006(0x2a);
  devbus.devices[0x75].unloaded = 0x02;   // Y and C loaded: S-Video
  d.buses.i2cs[2] = &devbus;
  CHECK(d.init() == Nv30Status::Ok);
  std::vector<uint8_t> vram(16u << 20, 0);
  Nv30DisplayDevice device(d.display, ByteView(vram.data(), vram.size()), Board::kVram, "NVIDIA NV31");
  CHECK(device.initialize());
  CHECK(device.mode_count() == n && d.display.head_active(device.active_head()) && d.display.head_output(device.active_head()) == 0);
  hardware::ConnectorInfo info;
  CHECK(device.connector_info(0, &info) && info.connected);
  CHECK(devbus.writes(0x75).back().second == nv30_ch7006_power(true, Nv30TvConnector::SVideo, 0x2a));
  device.shutdown();
  d.display.fini();   // before the bus goes
}

void display_device() {
  Board b(0x43);
  b.ddc0.edid = make_edid(true);
  CHECK(b.init() == Nv30Status::Ok);
  std::vector<uint8_t> vram(16u << 20, 0x55);
  Nv30DisplayDevice device(b.display, ByteView(vram.data(), vram.size()), Board::kVram, "NVIDIA NV43");
  CHECK(strcmp(device.name(), "NVIDIA NV43") == 0);
  CHECK(device.initialize());
  CHECK(device.primary_connector() == 0 && device.active_head() == 0);
  CHECK(device.mode_count() == 3 && device.width() == 1920 && device.height() == 1080 && device.current_mode() == 0);
  hardware::DisplayMode dm{};
  CHECK(device.mode_info(1, &dm) && dm.width == 1280 && dm.height == 1024);
  CHECK(!device.mode_info(3, &dm));
  // The framebuffer is cleared and drawn into.
  CHECK(vram[0] == 0);
  device.put_pixel(1, 0, 0x00123456);
  CHECK(vram[4] == 0x56 && vram[5] == 0x34 && vram[6] == 0x12);
  CHECK(device.set_mode(2) && device.width() == 1280 && device.height() == 720);
  CHECK(!device.set_mode(7));
  // Connectors.
  CHECK(device.connector_count() == 3);
  hardware::ConnectorInfo info;
  CHECK(device.connector_info(0, &info) && info.connected && info.type == ConnectorType::Dvi && strcmp(info.name, "DVI-1") == 0 &&
        info.preferred_width == 1920 && info.preferred_height == 1080);
  CHECK(device.connector_info(1, &info) && !info.connected && strcmp(info.name, "VGA-1") == 0);
  CHECK(!device.connector_info(5, &info));
  uint8_t edid[256];
  CHECK(device.read_edid(0, ByteView(edid, sizeof edid)) == 256 && device.read_edid(1, ByteView(edid, sizeof edid)) == 0);
  CHECK(device.mode_available(0, 1280, 1024) && !device.mode_available(0, 800, 600));
  hardware::MonitorMode mm[4];
  CHECK(device.device_modes(0, mm, 4) == 0);   // it has an EDID
  // A VGA monitor without EDID found by load: the VESA modes.
  b.load[1] = true;
  CHECK(device.refresh_connectors());
  CHECK(!device.refresh_connectors());
  CHECK(device.device_modes(1, mm, 4) == 3 && mm[0].width == 640 && mm[2].width == 1024);
  CHECK(device.set_display_mode(1, 800, 600));
  CHECK(device.primary_connector() == 1 && device.width() == 800 && device.mode_count() == 3);
  // OR C's CRT may use either head: head 0 (the lowest); the DVI's head was the same head, so nothing else is lit.
  CHECK(device.active_head() == 0 && b.display.head_output(0) == 2);
  CHECK(!device.set_display_mode(1, 1600, 1200));
  // The monitor goes away, comes back after a resume.
  CHECK(device.restore());
  device.shutdown();
  CHECK(!b.display.head_active(0) && device.width() == 0);
  // No monitor at all: initialize fails.
  Board none(0x43);
  CHECK(none.init() == Nv30Status::Ok);
  Nv30DisplayDevice empty(none.display, ByteView(vram.data(), vram.size()), Board::kVram, "x");
  CHECK(!empty.initialize());
  // A framebuffer too small for any mode of the monitor: no modes.
  Nv30DisplayDevice tiny(b.display, ByteView(vram.data(), 4096), Board::kVram, "tiny");
  CHECK(!tiny.initialize() || tiny.mode_count() == 0 || tiny.width() <= 32);
  CHECK(Nv30DisplayDevice::pitch_for(1) == 64 && Nv30DisplayDevice::pitch_for(1920) == 7680 && Nv30DisplayDevice::pitch_for(9000) == 0);
}

}  // namespace

int main() {
  output_list();
  edid_timings();
  fallback_and_fifo();
  panel_values();
  cursor_rule();
  ddc_adapter();
  init_and_detect();
  for (uint8_t chipset : {uint8_t{0x34}, uint8_t{0x40}, uint8_t{0x43}, uint8_t{0x46}}) analog_mode_set(chipset);
  tmds_mode_set();
  off_chip_and_lvds();
  refusals();
  cursor_on_model();
  flips();
  integrated_sd_tv();
  integrated_ctv_tv();
  external_tv();
  display_device();
  return nv30test::report("Nv30DisplayTest");
}
