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

// The display outputs of AmdEvergreenOutputs from a made-up Evergreen BIOS (FakeAmdEvergreenBios.hpp): the DVI-I's two paths merged
// into one output with its DAC and its UNIPHY, link B of the HDMI, the DisplayPort's HBR2 capability record, the DDC lines as byte
// offsets and bits, the hot-plug pins on DC_GPIO_HPD_A, the shared DDC line, the names, the S-Video path left out; the encoder
// classification; a BIOS without an object table; and every truncation and single-bit flip of the object table.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdEvergreenBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenOutputs.hpp"
#include "Utility/UniquePointer.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using namespace amdevgtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

OutputsStatus read(const std::vector<uint8_t>& bios, AmdEvergreenOutputs* out) {
  amd_atom::AmdAtomImage image;
  if (image.open(ConstByteView(bios.data(), bios.size())) != amd_atom::AtomError::None) return OutputsStatus::Malformed;
  static amd_atom::AtomDisplayPaths paths;   // about 6 KB: not on the stack
  return read_outputs(image, chip(0x6898), BoardIds{0x6898, 0, 0}, paths, out);
}

void test_board() {
  static AmdEvergreenOutputs o;
  CHECK(read(evergreen_board_image(), &o) == OutputsStatus::Ok);
  CHECK(o.count == 4 && o.skipped >= 1);
  const AmdEvergreenOutput& dvi = o.outputs[0];
  CHECK(dvi.connector == amd_radeon::AtomConnector::DviI && dvi.kind == ConnectorType::Dvi && strcmp(dvi.name, "DVI-1") == 0);
  CHECK(dvi.analog_encoder == 0x15 && dvi.analog_device == kCrt1 && dvi.digital_encoder == 0x1E && dvi.digital_device == kDfp1);
  CHECK(!dvi.link_b && dvi.devices == (kCrt1 | kDfp1) && dvi.drivable() && !dvi.panel() && !dvi.displayport());
  CHECK(dvi.has_ddc && dvi.ddc_id == kLine1 && !dvi.shared_ddc && dvi.hpd == 0);
  CHECK(dvi.ddc.mask_clk_reg == kDdc1 * 4u && dvi.ddc.en_clk_reg == (kDdc1 + 1) * 4u && dvi.ddc.y_clk_reg == (kDdc1 + 2) * 4u &&
        dvi.ddc.a_clk_reg == (kDdc1 + 3) * 4u);
  CHECK(dvi.ddc.mask_clk == 1u && dvi.ddc.mask_data == (1u << 8) && dvi.ddc.valid);
  const AmdEvergreenOutput& hdmi = o.outputs[1];
  CHECK(hdmi.connector == amd_radeon::AtomConnector::HdmiA && hdmi.kind == ConnectorType::Hdmi && strcmp(hdmi.name, "HDMI-1") == 0);
  CHECK(hdmi.digital_encoder == 0x1E && hdmi.link_b && hdmi.analog_encoder == 0 && hdmi.hpd == 1 && hdmi.shared_ddc);
  const AmdEvergreenOutput& dp = o.outputs[2];
  CHECK(dp.connector == amd_radeon::AtomConnector::DisplayPort && strcmp(dp.name, "DP-1") == 0 && dp.displayport());
  CHECK(dp.digital_encoder == 0x20 && dp.hbr2 && dp.hpd == 2 && dp.shared_ddc && dp.ddc_id == kLine3);
  const AmdEvergreenOutput& vga = o.outputs[3];
  CHECK(vga.connector == amd_radeon::AtomConnector::Vga && vga.kind == ConnectorType::Vga && strcmp(vga.name, "VGA-1") == 0);
  CHECK(vga.analog_encoder == 0x16 && vga.digital_encoder == 0 && vga.hpd == amd_radeon::kAtomNoHpd && vga.ddc_id == kLine2);
  // The DVI-I without its digital path is analog only.
  BoardOptions opt;
  opt.dvi_digital_path = false;
  CHECK(read(evergreen_board_image(opt), &o) == OutputsStatus::Ok);
  CHECK(o.count == 4 && o.outputs[0].digital_encoder == 0 && o.outputs[0].analog_encoder == 0x15);
}

void test_classification() {
  CHECK(encoder_is_analog(0x15) && encoder_is_analog(0x16) && encoder_is_analog(0x04) && !encoder_is_analog(0x1E));
  CHECK(encoder_is_internal(0x1E) && encoder_is_internal(0x20) && encoder_is_internal(0x21) && encoder_is_internal(0x25) &&
        encoder_is_internal(0x1F));
  CHECK(!encoder_is_internal(0x22) && !encoder_is_internal(0x23) && !encoder_is_internal(0x08));
  CHECK(strcmp(outputs_status_name(OutputsStatus::NoTable), "no object table") == 0);
  amd_atom::AtomI2cLine line;
  line.clk_mask_reg = 0x10, line.clk_mask_shift = 3, line.data_y_reg = 0x11, line.data_y_shift = 9, line.id = 0x97;
  const amd_radeon::RadeonI2cLines l = i2c_lines_of(line);
  CHECK(l.mask_clk_reg == 0x40 && l.mask_clk == 8 && l.y_data_reg == 0x44 && l.y_data == 512 && l.valid && l.id == 0x97);
  line.clk_mask_reg = 0;
  CHECK(!i2c_lines_of(line).valid);
}

void test_no_table() {
  static AmdEvergreenOutputs o;
  BoardOptions opt;
  opt.object_table = false;
  CHECK(read(evergreen_board_image(opt), &o) == OutputsStatus::NoTable && o.count == 0);
}

// The object table is untrusted: every prefix of it and every single-bit flip gives Ok or Malformed (or no table) and a bounded
// list, and never reads out of bounds (ASan).
void test_damage() {
  static AmdEvergreenOutputs o;
  const TableBytes header = object_header(BoardOptions());
  const std::vector<uint8_t> body = header.body();
  namespace data = hardware::amd_atom::data;
  auto image_with = [](const std::vector<uint8_t>& object_body) {
    amdatomtest::ImageBuilder ib;
    (void)ib.data(data::kGPIO_I2C_Info, gpio_i2c_body());
    (void)ib.data(data::kGPIO_Pin_LUT, pin_lut_body());
    (void)ib.data(data::kObject_Header, object_body, 1, 3);
    return ib.build();
  };
  uint32_t ok = 0;
  for (size_t len = 0; len <= body.size(); len += 3) {
    const OutputsStatus s = read(image_with(std::vector<uint8_t>(body.begin(), body.begin() + static_cast<long>(len))), &o);
    CHECK(s == OutputsStatus::Ok || s == OutputsStatus::Malformed || s == OutputsStatus::NoTable);
    CHECK(o.count <= kMaxOutputs);
    ok += s == OutputsStatus::Ok;
  }
  CHECK(ok >= 1);
  for (size_t byte = 0; byte < 0x180 && byte < body.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = body;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const OutputsStatus s = read(image_with(flipped), &o);
      CHECK(s != OutputsStatus::TooMany && o.count <= kMaxOutputs);
      for (uint32_t i = 0; i < o.count; ++i) {
        CHECK(o.outputs[i].name[0] != 0);
        CHECK(o.outputs[i].hpd == amd_radeon::kAtomNoHpd || o.outputs[i].hpd < 6);
      }
    }
  }
}

}  // namespace

int main() {
  test_board();
  test_classification();
  test_no_table();
  test_damage();
  if (g_failed) {
    printf("AmdEvergreenOutputsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenOutputsTest: all passed\n");
  return 0;
}
