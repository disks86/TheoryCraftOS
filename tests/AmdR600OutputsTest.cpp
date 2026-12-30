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

// Section 12 of docs/Hardware/AMD/R600R700.md, the output and mode facts: the outputs read from a made-up Object_Header (the DVI-I's
// two paths merged into one output with a DAC and a TMDS encoder, the HDMI on UNIPHY link B, DDC lines and HPD pins, the S-Video path
// left out, names), the SupportedDevicesInfo fallback when there is no object table, the EDID detailed timing descriptors (base block
// and CTA extension, the preferred flag, duplicates, interlaced/stereo/analog-composite refused), the HDMI vendor block, the DMT
// fallback modes, and every truncated prefix and single-bit flip of an EDID and of the image (no crash, no sanitizer report, sane
// results).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdR600Bios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Outputs.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace amdr600test;
using hardware::amd_radeon::AtomConnector;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kRv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);

struct Image {
  std::vector<uint8_t> bytes;
  amd_atom::AmdAtomImage image;
  bool open() { return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None; }
};

void test_object_table() {
  Image im{r600_board_image(), {}};
  CHECK(im.open());
  static amd_atom::AtomDisplayPaths paths;
  AmdR600Outputs out;
  CHECK(read_outputs(im.image, kRv770, AmdR600BoardIds{0x9440, 0x1002, 0x0001}, paths, &out) == AmdR600OutputsStatus::Ok);
  CHECK(out.object_table);
  CHECK(out.count == 4);   // DVI-I, VGA, HDMI, DP; the S-Video is not an output
  CHECK(out.skipped >= 1);
  const AmdR600Output& dvi = out.outputs[0];
  CHECK(dvi.connector == AtomConnector::DviI && dvi.kind == ConnectorType::Dvi);
  CHECK(dvi.analog_encoder == 0x15 && dvi.analog_device == kCrt1);
  CHECK(dvi.digital_encoder == 0x13 && dvi.digital_device == kDfp1 && !dvi.link_b);
  CHECK(dvi.devices == (kCrt1 | kDfp1));
  CHECK(dvi.has_ddc && dvi.ddc.id == kLine1 && dvi.ddc.mask_clk_reg == kDdc1 * 4u && dvi.ddc.mask_clk == 1u && dvi.ddc.mask_data == 0x100u);
  CHECK(dvi.ddc.en_clk_reg == (kDdc1 + 2) * 4u && dvi.ddc.y_clk_reg == (kDdc1 + 3) * 4u && dvi.ddc.a_clk_reg == (kDdc1 + 1) * 4u);
  CHECK(dvi.hpd == 0);
  CHECK(strcmp(dvi.name, "DVI-1") == 0);
  const AmdR600Output& vga = out.outputs[1];
  CHECK(vga.connector == AtomConnector::Vga && vga.analog_encoder == 0x16 && vga.digital_encoder == 0);
  CHECK(vga.has_ddc && vga.ddc.id == kLine2 && vga.hpd == amd_radeon::kAtomNoHpd);
  CHECK(strcmp(vga.name, "VGA-1") == 0);
  const AmdR600Output& hdmi = out.outputs[2];
  CHECK(hdmi.connector == AtomConnector::HdmiA && hdmi.kind == ConnectorType::Hdmi);
  CHECK(hdmi.digital_encoder == 0x1E && hdmi.link_b && hdmi.analog_encoder == 0 && hdmi.hpd == 1);
  CHECK(strcmp(hdmi.name, "HDMI-1") == 0);
  const AmdR600Output& dp = out.outputs[3];
  CHECK(dp.displayport() && dp.digital_encoder == 0x20 && dp.hpd == 2 && strcmp(dp.name, "DP-1") == 0);
  CHECK(!dp.external_encoder && !dp.router);

  // Without the TMDS path the DVI-I is analog only.
  BoardOptions o;
  o.second_dvi_path = false;
  Image im2{r600_board_image(o), {}};
  CHECK(im2.open());
  CHECK(read_outputs(im2.image, kRv770, AmdR600BoardIds{}, paths, &out) == AmdR600OutputsStatus::Ok);
  CHECK(out.outputs[0].digital_encoder == 0 && out.outputs[0].analog_encoder == 0x15);
}

void test_no_tables() {
  BoardOptions o;
  o.object_table = false;
  Image im{r600_board_image(o), {}};
  CHECK(im.open());
  static amd_atom::AtomDisplayPaths paths;
  AmdR600Outputs out;
  out.count = 3;
  CHECK(read_outputs(im.image, kRv770, AmdR600BoardIds{}, paths, &out) == AmdR600OutputsStatus::NoTable);
  CHECK(out.count == 0);
  CHECK(strcmp(outputs_status_name(AmdR600OutputsStatus::NoTable), "no output table") == 0);
}

void test_encoders() {
  for (uint8_t id : {0x04, 0x05, 0x15, 0x16}) CHECK(encoder_is_analog(id) && encoder_is_internal(id));
  for (uint8_t id : {0x13, 0x14, 0x19, 0x1E, 0x1F, 0x20, 0x21}) CHECK(!encoder_is_analog(id) && encoder_is_internal(id));
  for (uint8_t id : {0x00, 0x22, 0x23, 0xFF}) CHECK(!encoder_is_internal(id));
}

void test_dtd() {
  std::vector<uint8_t> b(18, 0);
  // 1920x1080@60 CEA: 148.5 MHz, 1920 + 88/44/280, 1080 + 4/5/45, +h +v.
  EdidBuilder::dtd(b, 0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);
  AmdR600Mode m;
  CHECK(edid_dtd_mode(ConstByteView(b.data(), 18), &m));
  CHECK(m.clock_khz == 148500 && m.hdisplay == 1920 && m.hsync_start == 2008 && m.hsync_end == 2052 && m.htotal == 2200);
  CHECK(m.vdisplay == 1080 && m.vsync_start == 1084 && m.vsync_end == 1089 && m.vtotal == 1125);
  CHECK(!m.nhsync && !m.nvsync && !m.csync);
  CHECK(m.refresh_millihz() == 60000);
  const amd_radeon::AtomCrtcTiming t = m.timing();
  CHECK(t.htotal == 2200 && t.vsync_end == 1089 && !t.nhsync);
  // Negative syncs.
  EdidBuilder::dtd(b, 0, 65000, 1024, 24, 136, 320, 768, 3, 6, 38, false, false);
  CHECK(edid_dtd_mode(ConstByteView(b.data(), 18), &m) && m.nhsync && m.nvsync && m.htotal == 1344 && m.vtotal == 806);
  // Interlaced, stereo, analog composite: refused.
  EdidBuilder::dtd(b, 0, 74250, 1920, 88, 44, 280, 540, 2, 5, 22, true, true, 0x80);
  CHECK(!edid_dtd_mode(ConstByteView(b.data(), 18), &m));
  EdidBuilder::dtd(b, 0, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true, 0x20);
  CHECK(!edid_dtd_mode(ConstByteView(b.data(), 18), &m));
  EdidBuilder::dtd(b, 0, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  b[17] = 0x00;   // analog composite
  CHECK(!edid_dtd_mode(ConstByteView(b.data(), 18), &m));
  // Digital composite: csync.
  b[17] = 0x10 | 0x02;
  CHECK(edid_dtd_mode(ConstByteView(b.data(), 18), &m) && m.csync && !m.nhsync);
  // A display descriptor (clock 0), a short view, a sync past the total.
  std::vector<uint8_t> z(18, 0);
  CHECK(!edid_dtd_mode(ConstByteView(z.data(), 18), &m));
  CHECK(!edid_dtd_mode(ConstByteView(b.data(), 17), &m));
  EdidBuilder::dtd(b, 0, 74250, 1280, 300, 200, 100, 720, 5, 5, 30, true, true);
  CHECK(!edid_dtd_mode(ConstByteView(b.data(), 18), &m));
}

EdidBuilder full_edid(bool hdmi) {
  EdidBuilder e;
  e.base_dtd(0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);
  e.base_dtd(1, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  e.add_cta(hdmi);
  e.cta_dtd(74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);   // a duplicate of base slot 1
  e.cta_dtd(27000, 720, 16, 62, 138, 480, 9, 6, 45, false, false);
  return e;
}

void test_edid_modes() {
  std::vector<uint8_t> edid = full_edid(true).build();
  AmdR600Mode modes[8];
  const uint32_t n = edid_modes(ConstByteView(edid.data(), edid.size()), ArrayView<AmdR600Mode>(modes, 8));
  CHECK(n == 3);
  CHECK(modes[0].hdisplay == 1920 && modes[0].preferred);
  CHECK(modes[1].hdisplay == 1280 && !modes[1].preferred);
  CHECK(modes[2].hdisplay == 720 && modes[2].vdisplay == 480);
  // The output array bounds the count.
  CHECK(edid_modes(ConstByteView(edid.data(), edid.size()), ArrayView<AmdR600Mode>(modes, 1)) == 1);
  AmdR600EdidSink sink;
  CHECK(edid_sink(ConstByteView(edid.data(), edid.size()), &sink) && sink.digital && sink.hdmi);
  std::vector<uint8_t> dvi = full_edid(false).build();
  CHECK(edid_sink(ConstByteView(dvi.data(), dvi.size()), &sink) && sink.digital && !sink.hdmi);
  EdidBuilder analog(false);
  std::vector<uint8_t> a = analog.build();
  CHECK(edid_sink(ConstByteView(a.data(), a.size()), &sink) && !sink.digital);
  CHECK(edid_modes(ConstByteView(a.data(), a.size()), ArrayView<AmdR600Mode>(modes, 8)) == 0);
  // A bad checksum in the extension drops only its DTDs; a bad base block drops everything.
  std::vector<uint8_t> bad = edid;
  bad[255] ^= 1;
  CHECK(edid_modes(ConstByteView(bad.data(), bad.size()), ArrayView<AmdR600Mode>(modes, 8)) == 2);
  CHECK(edid_sink(ConstByteView(bad.data(), bad.size()), &sink) && !sink.hdmi);
  bad = edid;
  bad[127] ^= 1;
  CHECK(edid_modes(ConstByteView(bad.data(), bad.size()), ArrayView<AmdR600Mode>(modes, 8)) == 0);
  CHECK(!edid_sink(ConstByteView(bad.data(), bad.size()), &sink));
  // All zeros past the header with a matching checksum is not an EDID.
  std::vector<uint8_t> zero(128, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  memcpy(zero.data(), header, 8);
  EdidBuilder::checksum(zero, 0);
  CHECK(!edid_sink(ConstByteView(zero.data(), zero.size()), &sink));
}

void test_fallback() {
  const ArrayView<const AmdR600Mode> f = fallback_modes();
  CHECK(f.size() == 3);
  CHECK(f[0].hdisplay == 640 && f[1].hdisplay == 800 && f[2].hdisplay == 1024 && f[2].preferred);
  for (const AmdR600Mode& m : f) {
    CHECK(m.sane());
    CHECK(m.refresh_millihz() > 59000 && m.refresh_millihz() < 61000);
  }
}

void test_edid_truncation_and_flips() {
  const std::vector<uint8_t> edid = full_edid(true).build();
  AmdR600Mode modes[16];
  AmdR600EdidSink sink;
  for (size_t len = 0; len <= edid.size(); ++len) {
    std::vector<uint8_t> part(edid.begin(), edid.begin() + static_cast<long>(len));
    const uint32_t n = edid_modes(ConstByteView(part.data(), part.size()), ArrayView<AmdR600Mode>(modes, 16));
    CHECK(len < 128 ? n == 0 : n >= 2);
    for (uint32_t i = 0; i < n; ++i) CHECK(modes[i].sane());
    (void)edid_sink(ConstByteView(part.data(), part.size()), &sink);
  }
  for (size_t bit = 0; bit < edid.size() * 8; ++bit) {
    std::vector<uint8_t> f = edid;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t n = edid_modes(ConstByteView(f.data(), f.size()), ArrayView<AmdR600Mode>(modes, 16));
    CHECK(n <= 16);
    for (uint32_t i = 0; i < n; ++i) CHECK(modes[i].sane());
    (void)edid_sink(ConstByteView(f.data(), f.size()), &sink);
  }
}

void test_image_truncation_and_flips() {
  const std::vector<uint8_t> base = r600_board_image();
  static amd_atom::AtomDisplayPaths paths;
  AmdR600Outputs out;
  for (size_t len = 0; len <= base.size(); len += 7) {
    Image im{std::vector<uint8_t>(base.begin(), base.begin() + static_cast<long>(len)), {}};
    if (!im.open()) continue;
    (void)read_outputs(im.image, kRv770, AmdR600BoardIds{}, paths, &out);
    CHECK(out.count <= kMaxOutputs);
  }
  // Single-bit flips across the tables (the ROM header and master tables are covered by the AtomBios unit's tests).
  for (size_t bit = amdatomtest::ImageBuilder::kFirstTable * 8; bit < base.size() * 8; ++bit) {
    Image im{base, {}};
    im.bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (!im.open()) continue;
    const AmdR600OutputsStatus s = read_outputs(im.image, kRv770, AmdR600BoardIds{}, paths, &out);
    CHECK(out.count <= kMaxOutputs);
    if (s != AmdR600OutputsStatus::Ok) CHECK(out.count == 0);
    for (uint32_t i = 0; i < out.count; ++i) CHECK(out.outputs[i].hpd < 6 || out.outputs[i].hpd == amd_radeon::kAtomNoHpd);
  }
}

}  // namespace

int main() {
  test_object_table();
  test_no_tables();
  test_encoders();
  test_dtd();
  test_edid_modes();
  test_fallback();
  test_edid_truncation_and_flips();
  test_image_truncation_and_flips();
  if (g_failed) {
    printf("AmdR600OutputsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR600OutputsTest: all passed\n");
  return 0;
}
