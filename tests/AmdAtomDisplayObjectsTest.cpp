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

// Host test of AmdAtomDisplayObjects (docs/Hardware/AMD/AtomBios.md 12.1-12.4): object id decoding with the reserved bits, the connector type
// table, GPIO_I2C_Info entries and lookup, the bit-banged DDC register sequence, GPIO_Pin_LUT HPD pins, and the Object_Header walk (skipped
// tags, encoder capability records and link B, router positions, mux states and I2C, connector DDC and HPD records) with every single-bit flip
// of the Object_Header and every truncated prefix of the image.
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A table built by offsets from its own start (header included); body() is what ImageBuilder::data wants.
struct TableBytes {
  std::vector<uint8_t> t;
  explicit TableBytes(uint32_t size) : t(size, 0) {}
  void u8(uint32_t at, uint8_t v) { t.at(at) = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, lo(v)); u8(at + 1, hi(v)); }
  std::vector<uint8_t> body() const { return std::vector<uint8_t>(t.begin() + 4, t.end()); }
};

constexpr uint16_t kDp = 0x3113, kVga = 0x3105, kSvideo = 0x3107, kHdmi = 0x310C, kEdpOther = 0x3114;
constexpr uint16_t kEncA = 0x2121, kEncB = 0x2215, kRouter = 0x4101, kGpu = 0x1100;

TableBytes object_header() {
  TableBytes h(0x200);
  h.u16(0x04, 0x0001 | 0x0004 | 0x0008 | 0x0010);   // CRT1, TV1, DFP1, CRT2
  h.u16(0x06, 0x100);   // connectors
  h.u16(0x08, 0x140);   // routers
  h.u16(0x0A, 0x0C0);   // encoders
  h.u16(0x0E, 0x020);   // paths
  // Display paths.
  h.u8(0x20, 6);
  uint32_t at = 0x24;
  auto add_path = [&](uint16_t tag, uint16_t conn, std::vector<uint16_t> objects) {
    h.u16(at, tag);
    h.u16(at + 2, static_cast<uint16_t>(8 + 2 * objects.size()));
    h.u16(at + 4, conn);
    h.u16(at + 6, kGpu);
    for (size_t i = 0; i < objects.size(); ++i) h.u16(at + 8 + 2 * static_cast<uint32_t>(i), objects[i]);
    at += 8 + 2 * static_cast<uint32_t>(objects.size());
  };
  add_path(0x0008, kDp, {kEncA, kRouter});   // DFP1 -> DP through a router
  add_path(0x0001, kVga, {kEncB, 0x2900});   // CRT1 -> VGA; the second id has reserved bit 11 set: ignored
  add_path(0x0004, kSvideo, {kEncA});        // TV1: skipped
  add_path(0x0080, kHdmi, {kEncA});          // DFP2 not in usDeviceSupport: skipped
  add_path(0x0010, 0x3108, {kEncB});         // CRT2 on connector id 8 (unknown type): skipped
  add_path(0x0010, 0xB105, {kEncB});         // reserved bit 15 in the connector id: skipped
  // Encoders.
  h.u8(0x0C0, 2);
  h.u16(0x0C4, kEncA); h.u16(0x0C8, 0x0E0);
  h.u16(0x0CC, kEncB); h.u16(0x0D0, 0x0F0);
  h.u8(0x0E0, 3); h.u8(0x0E1, 2);                     // an unrelated record (type 3) first
  h.u8(0x0E2, 20); h.u8(0x0E3, 4); h.u16(0x0E4, 0x3);  // encoder cap: HBR2 capable and enabled
  h.u8(0x0E6, 0xFF); h.u8(0x0E7, 2);
  h.u8(0x0F0, 0xFF); h.u8(0x0F1, 2);
  // Connectors.
  h.u8(0x100, 3);
  h.u16(0x104, kDp); h.u16(0x108, 0x120);
  h.u16(0x10C, kVga); h.u16(0x110, 0x130);
  h.u16(0x114, kHdmi); h.u16(0x118, 0x138);
  h.u8(0x120, 1); h.u8(0x121, 4); h.u8(0x122, 0x91); h.u8(0x123, 0);   // I2C
  h.u8(0x124, 2); h.u8(0x125, 4); h.u8(0x126, 7); h.u8(0x127, 1);      // HPD
  h.u8(0x128, 0xFF); h.u8(0x129, 2);
  h.u8(0x130, 1); h.u8(0x131, 4); h.u8(0x132, 0x90);
  h.u8(0x134, 0); h.u8(0x135, 2);   // type 0 ends the list
  h.u8(0x138, 0xFF); h.u8(0x139, 2);
  // Routers.
  h.u8(0x140, 1);
  h.u16(0x144, kRouter); h.u16(0x146, 0x160); h.u16(0x148, 0x170);
  h.u8(0x160, 1); h.u16(0x161, kEncA); h.u8(0x163, 3); h.u16(0x164, kEdpOther); h.u16(0x166, kDp); h.u16(0x168, kHdmi);
  h.u8(0x170, 1); h.u8(0x171, 4); h.u8(0x172, 0x92); h.u8(0x173, 0xE0);                                 // I2C: line 0x92, address 0x70
  h.u8(0x174, 14); h.u8(0x175, 7); h.u8(0x176, 1); h.u8(0x177, 5); h.u8(0x178, 0x10); h.u8(0x179, 0x20); h.u8(0x17A, 0x30);   // DDC mux
  h.u8(0x17B, 15); h.u8(0x17C, 5); h.u8(0x17D, 2); h.u8(0x17E, 6); h.u8(0x17F, 0x40);                  // CD mux: room for position 0 only
  h.u8(0x180, 0xFF); h.u8(0x181, 2);
  return h;
}

std::vector<uint8_t> gpio_i2c_body() {
  std::vector<uint8_t> b(3 * 27, 0);
  auto entry = [&](uint32_t i, uint16_t clk_mask, uint8_t id, uint8_t shift) {
    uint8_t* e = b.data() + i * 27;
    for (uint32_t r = 0; r < 8; ++r) {
      const uint16_t reg = static_cast<uint16_t>(r == 0 ? clk_mask : 0x1F90 + r);
      e[r * 2] = lo(reg);
      e[r * 2 + 1] = hi(reg);
    }
    e[0x10] = id;
    for (uint32_t s = 0; s < 8; ++s) e[0x11 + s] = static_cast<uint8_t>(shift + (s >= 4 ? 8 : 0));
  };
  entry(0, 0x1F90, 0x90, 0);
  entry(1, 0, 0x91, 1);        // clock mask register 0: not valid
  entry(2, 0x1F98, 0x91, 2);   // the valid line 0x91: hardware capable, engine 1, mux 1
  return b;
}

std::vector<uint8_t> pin_lut_body() {
  std::vector<uint8_t> b;
  auto entry = [&](uint16_t reg, uint8_t shift, uint8_t id) { b.insert(b.end(), {lo(reg), hi(reg), shift, id}); };
  entry(0x1F94, 8, 7);
  entry(0x1F94, 26, 9);
  entry(0x1F94, 3, 10);
  entry(0x1234, 0, 11);
  entry(0x1F94, 0, 12);
  entry(0x1F94, 28, 13);
  return b;
}

struct Built {
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
};
bool build(Built& b, const std::vector<uint8_t>& object_body, uint8_t crev = 3) {
  ImageBuilder ib;
  (void)ib.data(data::kGPIO_I2C_Info, gpio_i2c_body());
  (void)ib.data(data::kGPIO_Pin_LUT, pin_lut_body());
  (void)ib.data(data::kObject_Header, object_body, 1, crev);
  b.bytes = ib.build();
  return b.image.open(ConstByteView(b.bytes.data(), b.bytes.size())) == AtomError::None;
}

void test_object_ids() {
  const AtomObjectId dp = decode_object_id(kDp);
  CHECK(dp.valid && dp.id == 0x13 && dp.enum_id == 1 && dp.type == 3);
  const AtomObjectId b = decode_object_id(kEncB);
  CHECK(b.valid && b.enum_id == 2 && b.type == 2 && b.id == 0x15);
  CHECK(!decode_object_id(0x0800).valid && !decode_object_id(0x8000).valid && decode_object_id(0x7700).valid);
  struct C { uint8_t id; AtomConnectorType type; };
  for (C c : {C{0, AtomConnectorType::Unknown}, C{1, AtomConnectorType::DviI}, C{2, AtomConnectorType::DviI}, C{3, AtomConnectorType::DviD},
              C{4, AtomConnectorType::DviD}, C{5, AtomConnectorType::Vga}, C{6, AtomConnectorType::Composite}, C{7, AtomConnectorType::Svideo},
              C{8, AtomConnectorType::Unknown}, C{9, AtomConnectorType::Unknown}, C{10, AtomConnectorType::Din9}, C{11, AtomConnectorType::Unknown},
              C{12, AtomConnectorType::HdmiA}, C{13, AtomConnectorType::HdmiB}, C{14, AtomConnectorType::Lvds}, C{15, AtomConnectorType::Din9},
              C{16, AtomConnectorType::Unknown}, C{18, AtomConnectorType::Unknown}, C{19, AtomConnectorType::DisplayPort},
              C{20, AtomConnectorType::Edp}, C{21, AtomConnectorType::Unknown}}) {
    bool known = false;
    CHECK(connector_type_of(c.id, &known) == c.type && known);
  }
  bool known = true;
  CHECK(connector_type_of(22, &known) == AtomConnectorType::Unknown && !known);
}

void test_i2c_and_hpd() {
  Built b;
  CHECK(build(b, object_header().body()));
  CHECK(i2c_line_count(b.image) == 3);
  AtomI2cLine line;
  bool valid = true;
  CHECK(i2c_line_at(b.image, 1, &line, &valid) == AtomError::None && !valid);
  CHECK(i2c_line_at(b.image, 3, &line, &valid) == AtomError::BadArgument);
  CHECK(find_i2c_line(b.image, 0x91, &line) == AtomError::None);
  CHECK(line.clk_mask_reg == 0x1F98 && line.data_a_reg == 0x1F97 && line.clk_en_shift == 2 && line.data_en_shift == 10);
  CHECK(line.hw_capable && line.engine_id == 1 && line.line_mux == 1 && !line.mm_engine);
  CHECK(find_i2c_line(b.image, 0x90, &line) == AtomError::None && line.hw_capable && line.engine_id == 1 && line.line_mux == 0 && line.clk_mask_reg == 0x1F90);
  CHECK(find_i2c_line(b.image, 0x55, &line) == AtomError::BadArgument);

  uint8_t pin = 9;
  for (auto [id, want] : {std::pair<uint8_t, uint8_t>{7, 2}, {9, 5}, {10, 0}, {11, 0}, {12, 1}, {13, 6}, {99, 0}}) {
    CHECK(hpd_pin_of(b.image, id, 0x1F94, &pin) == AtomError::None && pin == want);
  }
  CHECK(hpd_pin_of(b.image, 7, 0x1F95, &pin) == AtomError::None && pin == 0);   // another HPD register: none

  Built none;
  ImageBuilder ib;
  none.bytes = ib.build();
  CHECK(none.image.open(ConstByteView(none.bytes.data(), none.bytes.size())) == AtomError::None);
  CHECK(i2c_line_count(none.image) == 0);
  CHECK(find_i2c_line(none.image, 0x90, &line) == AtomError::TableMissing);
  CHECK(hpd_pin_of(none.image, 7, 0x1F94, &pin) == AtomError::TableMissing);
  auto paths = std::make_unique<AtomDisplayPaths>();
  CHECK(read_display_paths(none.image, paths.get()) == AtomError::TableMissing);
}

void test_bit_bang() {
  AtomI2cLine line;
  line.hw_capable = true;
  line.clk_mask_reg = 0x10, line.clk_en_reg = 0x11, line.clk_y_reg = 0x12, line.clk_a_reg = 0x13;
  line.data_mask_reg = 0x20, line.data_en_reg = 0x21, line.data_y_reg = 0x22, line.data_a_reg = 0x23;
  line.clk_mask_shift = 0, line.clk_en_shift = 1, line.clk_y_shift = 2, line.clk_a_shift = 3;
  line.data_mask_shift = 4, line.data_en_shift = 5, line.data_y_shift = 6, line.data_a_shift = 7;
  FakeAtomHost host;
  host.regs[0x10] = 0x10000 | 0x100;
  host.regs[0x11] = 0xFF;
  host.regs[0x13] = 0xFF;
  host.regs[0x21] = 0xFF;
  host.regs[0x23] = 0xFF;
  AmdAtomGpioI2c gpio(host, line);
  gpio.prepare();
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  for (const auto& a : host.log)
    if (a.kind == 'w') writes.push_back({a.index, a.value});
  const std::vector<std::pair<uint32_t, uint32_t>> want = {
      {0x10, 0x100}, {0x13, 0xFF & ~0x8u}, {0x23, 0xFF & ~0x80u}, {0x11, 0xFF & ~0x2u}, {0x21, 0xFF & ~0x20u}, {0x10, 0x101}, {0x20, 0x10}};
  CHECK(writes == want);
  gpio.set_clock(false);
  CHECK(host.regs[0x11] == (0xFDu | 0x2u));
  gpio.set_clock(true);
  CHECK(host.regs[0x11] == 0xFD);
  gpio.set_data(false);
  CHECK(host.regs[0x21] == 0xFF);
  host.regs[0x12] = 0x4;
  host.regs[0x22] = 0;
  CHECK(gpio.clock() && !gpio.data());
  gpio.finish();
  CHECK(host.regs[0x10] == 0x100 && host.regs[0x20] == 0);
  // A line that is not hardware capable leaves bit 16 alone.
  line.hw_capable = false;
  FakeAtomHost h2;
  h2.regs[0x10] = 0x10000;
  AmdAtomGpioI2c g2(h2, line);
  g2.prepare();
  CHECK(h2.regs[0x10] == 0x10001);
}

void test_display_paths() {
  Built b;
  CHECK(build(b, object_header().body()));
  auto owner = std::make_unique<AtomDisplayPaths>();
  AtomDisplayPaths* paths = owner.get();
  CHECK(read_display_paths(b.image, paths) == AtomError::None);
  CHECK(paths->declared == 6 && paths->count == 2 && paths->skipped == 4 && paths->device_support == 0x1D);
  const AtomDisplayPath& dp = paths->paths[0];
  CHECK(dp.device_tag == 0x8 && dp.connector_object == kDp && dp.gpu_object == kGpu && dp.connector_type == AtomConnectorType::DisplayPort);
  CHECK(dp.encoder_count == 1 && dp.encoders[0].object == kEncA && dp.encoders[0].found && !dp.encoders[0].linkb);
  CHECK(dp.encoders[0].has_cap_record && dp.encoders[0].hbr2_capable && dp.encoders[0].hbr2_enabled);
  CHECK(dp.router_count == 1);
  const AtomPathRouter& r = dp.routers[0];
  CHECK(r.found && r.position == 1 && r.has_i2c && r.i2c_line == 0x92 && r.i2c_address == 0x70);
  CHECK(r.has_ddc_mux && r.ddc_mux_type == 1 && r.ddc_mux_pin == 5 && r.ddc_mux_state == 0x20);
  CHECK(!r.has_cd_mux);   // its record has a state for position 0 only
  CHECK(dp.has_ddc && dp.ddc_line == 0x91 && dp.has_hpd && dp.hpd_gpio_id == 7 && dp.plugged_pin_state == 1);
  const AtomDisplayPath& vga = paths->paths[1];
  CHECK(vga.connector_type == AtomConnectorType::Vga && vga.encoder_count == 1 && vga.encoders[0].linkb && vga.encoders[0].found);
  CHECK(!vga.encoders[0].has_cap_record && vga.has_ddc && vga.ddc_line == 0x90 && !vga.has_hpd && vga.router_count == 0);

  // crev 1: refused. A path size below 8: malformed.
  CHECK(build(b, object_header().body(), 1));
  CHECK(read_display_paths(b.image, paths) == AtomError::BadRevision);
  TableBytes bad = object_header();
  bad.u16(0x26, 6);
  CHECK(build(b, bad.body()));
  CHECK(read_display_paths(b.image, paths) == AtomError::TableMalformed);
  // A path with more objects than kMaxPathObjects.
  bad = object_header();
  bad.u16(0x26, static_cast<uint16_t>(8 + 2 * (kMaxPathObjects + 1)));
  CHECK(build(b, bad.body()));
  CHECK(read_display_paths(b.image, paths) == AtomError::TableMalformed);
  // A record list with no terminator runs into the end of the reach and fails, never loops.
  bad = object_header();
  for (uint32_t at = 0x120; at < 0x200; at += 2) { bad.u8(at, 3); bad.u8(at + 1, 2); }
  CHECK(build(b, bad.body()));
  CHECK(read_display_paths(b.image, paths) == AtomError::TableMalformed);

  // Every single-bit flip of the Object_Header.
  Built base;
  CHECK(build(base, object_header().body()));
  const uint32_t table_at = base.bytes[ImageBuilder::kMasterData + 4 + 2 * data::kObject_Header] |
                            (base.bytes[ImageBuilder::kMasterData + 5 + 2 * data::kObject_Header] << 8);
  uint32_t walked = 0;
  for (uint64_t bit = uint64_t{table_at} * 8; bit < (uint64_t{table_at} + 0x200) * 8; ++bit) {
    std::vector<uint8_t> flipped = base.bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage image;
    if (image.open(ConstByteView(flipped.data(), flipped.size())) != AtomError::None) continue;
    if (read_display_paths(image, paths) == AtomError::None) {
      ++walked;
      CHECK(paths->count <= kMaxDisplayPaths);
      for (uint32_t i = 0; i < paths->count; ++i) CHECK(paths->paths[i].encoder_count + paths->paths[i].router_count <= kMaxPathObjects);
    }
  }
  CHECK(walked > 1000);
  // Every truncated prefix of the image (the bytes after it gone).
  for (uint64_t n = 0; n < base.bytes.size(); ++n) {
    std::vector<uint8_t> prefix(base.bytes.begin(), base.bytes.begin() + n);
    AmdAtomImage image;
    if (image.open(ConstByteView(prefix.data(), prefix.size())) != AtomError::None) continue;
    (void)read_display_paths(image, paths);
    AtomI2cLine line;
    (void)find_i2c_line(image, 0x91, &line);
    uint8_t pin = 0;
    (void)hpd_pin_of(image, 7, 0x1F94, &pin);
  }
}

}  // namespace

int main() {
  test_object_ids();
  test_i2c_and_hpd();
  test_bit_bang();
  test_display_paths();
  if (g_failed) {
    printf("AmdAtomDisplayObjectsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomDisplayObjectsTest: all passed\n");
  return 0;
}
