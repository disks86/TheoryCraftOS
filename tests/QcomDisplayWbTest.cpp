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

// Writeback and the CDM (DisplayMdpDpu.md 5.13) against a register model: DST_FORMAT for alpha, no-alpha, YUV, 10-bit and UBWC
// formats; the exact write order of an output with and without the XY-ROI feature and every refused output; UBWC output per encoder
// version; non-real-time QoS and CDP; the WB and CDM source muxes; crop and clock force; the CDM sequence for 4:2:0 HDMI packing,
// 4:2:2 and 10-bit writeback, the DPU < 5 form without a mux, and a catalog without a CDM.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayWb.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

static SurfaceLayout linear_layout(const PixelFormat& f, uint32_t w, uint32_t h) {
  SurfaceBuffer buffer{};
  buffer.address[0] = 0x10000000;
  buffer.pitch[0] = w * f.bytes_per_pixel;
  if (f.planes > 1) {
    buffer.address[1] = 0x10000000 + uint64_t{w} * h * f.bytes_per_pixel;
    buffer.pitch[1] = w * f.bytes_per_pixel;
  }
  SurfaceLayout layout{};
  CHECK(layout_surface(f, w, h, buffer, &layout) == BlockError::None);
  return layout;
}

static void test_dst_format() {
  const PixelFormat& argb = *find_format(FormatId::Argb8888, false);
  const PixelFormat& xrgb = *find_format(FormatId::Xrgb8888, false);
  CHECK(encode_wb_dst_format(xrgb, true) == 0x277ffu);   // alpha bits present but no alpha: C3 enable, alpha from ALPHA_X
  CHECK((encode_wb_dst_format(argb, true) & (1u << 14)) == 0 && (encode_wb_dst_format(argb, true) & (1u << 8)) != 0);
  CHECK((encode_wb_dst_format(argb, false) & (1u << 14)) != 0);   // no PIPE_ALPHA: always ALPHA_X
  const PixelFormat& nv12 = *find_format(FormatId::Nv12, false);
  CHECK(encode_wb_dst_format(nv12, true) == (0x3fu | 1u << 15 | 1u << 9 | 1u << 12 | 1u << 17 | 2u << 19 | 3u << 23));
  CHECK((encode_wb_dst_format(*find_format(FormatId::P010, false), true) & (1u << 21)) != 0);
  CHECK((encode_wb_dst_format(*find_format(FormatId::Xrgb8888, true), true) & (1u << 31)) != 0);
  CHECK((encode_wb_dst_format(*find_format(FormatId::Rgb565, false), true) & (1u << 8)) == 0);
}

static void test_output() {
  const Catalog& c = *find_catalog(5, 0);   // SM8150 WB_2: every feature
  const WbConfig& wbc = c.wb[0];
  const uint32_t b = wbc.base;
  const PixelFormat& xrgb = *find_format(FormatId::Xrgb8888, false);
  const SsppUbwc no_ubwc{0, 0, 15};
  WbOutput out{&xrgb, 1920, 1080, linear_layout(xrgb, 1920, 1080), {0, 0, 0, 0}, false};
  {
    RegisterModel mdp("mdp", kMdpLength);
    Wb wb(mdp, c, wbc);
    CHECK(wb.set_output(out, no_ubwc) == BlockError::None);
    CHECK(mdp.wrote_exactly({{b + 0x78, 0xff}, {b + 0x00, 0x277ff}, {b + 0x04, 0}, {b + 0x08, 0x03020001}, {b + 0x1c, 7680}, {b + 0x20, 0},
                             {b + 0x74, 1080u << 16 | 1920u}, {b + 0x48, 0}, {b + 0x2b0, 0}, {b + 0x0c, 0x10000000}, {b + 0x10, 0},
                             {b + 0x14, 0}, {b + 0x18, 0}, {b + 0x2c0, 1080u << 16 | 1920u}, {b + 0x2c4, 0}, {b + 0x74, 1080u << 16 | 1920u}}));
  }
  // A region of interest with an offset, and a secure buffer.
  {
    RegisterModel mdp("mdp", kMdpLength);
    Wb wb(mdp, c, wbc);
    WbOutput roi = out;
    roi.roi = {100, 50, 640, 480};
    roi.secure = true;
    CHECK(wb.set_output(roi, no_ubwc) == BlockError::None);
    CHECK(mdp.peek(b + 0x2c4) == (50u << 16 | 100u) && mdp.peek(b + 0x74) == (480u << 16 | 640u) && mdp.peek(b + 0x2b0) == 1);
    // Refused: outside the image, wider than the line, no format, empty image; nothing written.
    RegisterModel bad("mdp", kMdpLength);
    Wb refuse(bad, c, wbc);
    roi.roi = {1900, 0, 100, 10};
    CHECK(refuse.set_output(roi, no_ubwc) == BlockError::BadArgument);
    WbOutput wide{&xrgb, 8192, 16, linear_layout(xrgb, 1, 1), {0, 0, 0, 0}, false};
    CHECK(refuse.set_output(wide, no_ubwc) == BlockError::BadArgument);
    WbOutput none = out;
    none.format = nullptr;
    CHECK(refuse.set_output(none, no_ubwc) == BlockError::BadArgument);
    WbOutput empty = out;
    empty.height = 0;
    CHECK(refuse.set_output(empty, no_ubwc) == BlockError::BadArgument && bad.writes().empty());
  }
  // Without the XY-ROI and YUV features: no offset, no YUV, no OUT_IMAGE_SIZE.
  {
    WbConfig plain = wbc;
    plain.features = feature::kWbQos;
    RegisterModel mdp("mdp", kMdpLength);
    Wb wb(mdp, c, plain);
    WbOutput roi = out;
    roi.roi = {0, 0, 640, 480};
    CHECK(wb.set_output(roi, no_ubwc) == BlockError::None && mdp.writes_to(b + 0x2c0).empty() && mdp.peek(b + 0x74) == (480u << 16 | 640u));
    roi.roi = {8, 0, 640, 480};
    CHECK(wb.set_output(roi, no_ubwc) == BlockError::BadArgument);
    const PixelFormat& nv12 = *find_format(FormatId::Nv12, false);
    WbOutput yuv{&nv12, 64, 64, linear_layout(nv12, 64, 64), {0, 0, 0, 0}, false};
    CHECK(wb.set_output(yuv, no_ubwc) == BlockError::BadArgument);
    const PixelFormat& ubwc = *find_format(FormatId::Xrgb8888, true);
    WbOutput compressed{&ubwc, 64, 64, out.layout, {0, 0, 0, 0}, false};
    CHECK(wb.set_output(compressed, SsppUbwc{1u << 28, 7, 15}) == BlockError::BadArgument);
  }
  // UBWC output: OP_MODE bit 0, WRITE_CONFIG = hbb << 8, UBWC_STATIC_CTRL only for encoders 1.0 and 2.0.
  {
    const PixelFormat& ubwc = *find_format(FormatId::Xrgb8888, true);
    WbOutput compressed{&ubwc, 64, 64, out.layout, {0, 0, 0, 0}, false};
    RegisterModel mdp("mdp", kMdpLength);
    Wb wb(mdp, c, wbc);
    CHECK(wb.set_output(compressed, SsppUbwc{1u << 28, 7, 15}) == BlockError::None);
    CHECK(mdp.peek(b + 0x04) == 1 && mdp.peek(b + 0x48) == 2u << 8 && mdp.peek(b + 0x144) == (7u | 2u << 4 | 1u << 8));
    CHECK((mdp.peek(b) & (1u << 31)) != 0);
    RegisterModel v2("mdp", kMdpLength);
    Wb wb2(v2, c, wbc);
    CHECK(wb2.set_output(compressed, SsppUbwc{2u << 28, 6, 16}) == BlockError::None && v2.peek(b + 0x144) == (6u | 3u << 4));
    RegisterModel v4("mdp", kMdpLength);
    Wb wb4(v4, c, wbc);
    CHECK(wb4.set_output(compressed, SsppUbwc{4u << 28, 6, 16}) == BlockError::None && v4.writes_to(b + 0x144).empty());
    CHECK(wb4.set_output(compressed, SsppUbwc{0, 0, 16}) == BlockError::BadArgument);
    CHECK(wb4.set_output(compressed, SsppUbwc{4u << 28, 6, 12}) == BlockError::BadArgument);
  }
}

static void test_qos_cdp_mux() {
  const Catalog& c = *find_catalog(5, 0);
  const WbConfig& wbc = c.wb[0];
  const uint32_t b = wbc.base;
  RegisterModel mdp("mdp", kMdpLength);
  Wb wb(mdp, c, wbc);
  CHECK(wb.set_qos() == BlockError::None);
  const PerfConfig& perf = *c.perf;
  const uint64_t creq = select_creq_lut(perf.qos_lut[2], 0);
  CHECK(mdp.wrote_exactly({{b + 0x84, perf.danger_lut[2]}, {b + 0x88, perf.safe_lut[2]}, {b + 0x98, static_cast<uint32_t>(creq)},
                           {b + 0x9c, static_cast<uint32_t>(creq >> 32)}, {b + 0x90, 1}}));
  WbConfig four = wbc;
  four.features &= ~feature::kWbQos8Lvl;
  RegisterModel m4("mdp", kMdpLength);
  Wb wb4(m4, c, four);
  CHECK(wb4.set_qos() == BlockError::None && m4.peek(b + 0x8c) == static_cast<uint32_t>(creq) && m4.writes_to(b + 0x98).empty());
  four.features &= ~(feature::kWbQos | feature::kWbCdp);
  CHECK(wb4.set_qos() == BlockError::Unsupported && wb4.set_cdp(*find_format(FormatId::Xrgb8888, false)) == BlockError::Unsupported);
  // CDP: non-real-time write CDP is off on SM8150 ({true, false}): no enable bit.
  CHECK(wb.set_cdp(*find_format(FormatId::Xrgb8888, true)) == BlockError::None && mdp.peek(b + 0x2b4) == (8u | 2u | 4u));
  // WB_MUX keeps its upper bits.
  mdp.poke(b + 0x150, 0xabc0);
  wb.bind_pingpong(3);
  CHECK(mdp.peek(b + 0x150) == 0xabc3);
  wb.bind_pingpong(kPingpongCwbFirst + 1);
  CHECK(mdp.peek(b + 0x150) == 0xabcd);
  wb.bind_pingpong(kPingpongCwbFirst + 2);
  CHECK(mdp.peek(b + 0x150) == 0xabcb);
  wb.bind_pingpong(kNoBlock);
  CHECK(mdp.peek(b + 0x150) == 0xabcf);
  wb.set_crop(true, 16, 32);
  CHECK(mdp.peek(b + 0x158) == (32u << 16 | 16u) && mdp.peek(b + 0x154) == 1);
  wb.set_crop(false, 0, 0);
  CHECK(mdp.peek(b + 0x154) == 0);
  CHECK(wb.force_clock(true) == BlockError::Unsupported);
  const Catalog& c9 = *find_catalog(9, 0);
  RegisterModel m9("mdp", kMdpLength);
  Wb wb9(m9, c9, c9.wb[0]);
  CHECK(wb9.force_clock(true) == BlockError::None && m9.peek(c9.wb[0].base + 0x178) == 1);
  CHECK(wb9.force_clock(false) == BlockError::None && m9.peek(c9.wb[0].base + 0x178) == 0);
}

static void test_cdm() {
  CdwnMethod h, v;
  CHECK(cdm_methods(ChromaSampling::Full, &h, &v) && h == CdwnMethod::Disabled && v == CdwnMethod::Disabled);
  CHECK(cdm_methods(ChromaSampling::H2v1, &h, &v) && h == CdwnMethod::Cosite && v == CdwnMethod::Disabled);
  CHECK(cdm_methods(ChromaSampling::Yuv420, &h, &v) && h == CdwnMethod::Cosite && v == CdwnMethod::Offsite);
  CHECK(!cdm_methods(ChromaSampling::H1v2, &h, &v));

  const Catalog& c = *find_catalog(5, 0);
  const uint32_t b = c.cdm.base;
  // NV12 for DisplayPort (HDMI packing) from PINGPONG_1.
  {
    RegisterModel mdp("mdp", kMdpLength);
    Cdm cdm(mdp, c);
    mdp.poke(b + 0x224, 0x30);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::Nv12, false), 3840, 2160, CdmOutput::Hdmi, 1}) == BlockError::None);
    const auto w = mdp.writes();
    CHECK(w.size() == 17 + 3 + 1 + 3 + 1 + 2);
    CHECK(w[0].offset == b + 4 && w[0].value == (0x083u | 0x102u << 16) && w[16].offset == b + 0x44 && w[16].value == 0x200);
    CHECK(w[17].offset == b + 0x110 && w[17].value == 0x16 && w[19].offset == b + 0x118 && w[19].value == 0x0100009e);
    CHECK(w[20].offset == b + 0x12c && w[20].value == 0x00060002);
    CHECK(w[21].offset == b + 0x130 && w[21].value == (2160u << 16 | 3840u));
    CHECK(w[22].offset == b + 0x100 && w[22].value == (1u | 2u | 4u | 2u << 3 | 3u << 5 | 1u << 7));
    CHECK(w[23].offset == b + 0x104 && w[23].value == 0x3ffu << 16);
    CHECK(w[24].offset == b + 0x224 && w[24].value == 0x31);
    CHECK(w[25].offset == b && w[25].value == 5 && w[26].offset == b + 0x200 && w[26].value == (1u | 3u << 1));
  }
  // UYVY (4:2:2) writeback from a CWB pingpong: only the horizontal co-sited filter, no packing.
  {
    RegisterModel mdp("mdp", kMdpLength);
    Cdm cdm(mdp, c);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::Uyvy, false), 640, 480, CdmOutput::Writeback, kPingpongCwbFirst}) == BlockError::None);
    CHECK(mdp.peek(b + 0x100) == (1u | 2u | 2u << 3 | 1u << 7) && mdp.writes_to(b + 0x12c).empty() && mdp.writes_to(b + 0x11c).empty());
    CHECK(mdp.peek(b + 0x224) == 0xd && mdp.peek(b + 0x200) == 0);
  }
  // P010: 10-bit output (bit 7 clear).
  {
    RegisterModel mdp("mdp", kMdpLength);
    Cdm cdm(mdp, c);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::P010, false), 64, 64, CdmOutput::Writeback, 0}) == BlockError::None);
    CHECK((mdp.peek(b + 0x100) & (1u << 7)) == 0 && mdp.peek(b + 0x224) == 0);
    CHECK(cdm.disable() == BlockError::None && mdp.peek(b) == 0 && mdp.peek(b + 0x100) == 0 && mdp.peek(b + 0x224) == 0xf);
    // Explicit methods: off entirely.
    CHECK(cdm.setup_cdwn(CdwnMethod::Disabled, CdwnMethod::Disabled, false, 64, 64) == BlockError::None && mdp.peek(b + 0x100) == 0x80);
    CHECK(cdm.setup_cdwn(CdwnMethod::Average, CdwnMethod::PixelDrop, true, 64, 64) == BlockError::None &&
          mdp.peek(b + 0x100) == (1u | 2u | 4u | 1u << 3));
  }
  // Refused: RGB, empty or oversized output; nothing written.
  {
    RegisterModel mdp("mdp", kMdpLength);
    Cdm cdm(mdp, c);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::Xrgb8888, false), 64, 64, CdmOutput::Hdmi, 0}) == BlockError::BadArgument);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::Nv12, false), 0, 64, CdmOutput::Hdmi, 0}) == BlockError::BadArgument);
    CHECK(cdm.enable(CdmSetup{nullptr, 64, 64, CdmOutput::Hdmi, 0}) == BlockError::BadArgument);
    CHECK(cdm.setup_cdwn(CdwnMethod::Cosite, CdwnMethod::Disabled, false, 0x10000, 1) == BlockError::BadArgument && mdp.writes().empty());
  }
  // DPU 4: no CDM_MUX.
  {
    const Catalog& c4 = *find_catalog(4, 0);
    RegisterModel mdp("mdp", kMdpLength);
    Cdm cdm(mdp, c4);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::Nv12, false), 64, 64, CdmOutput::Hdmi, 0}) == BlockError::None);
    CHECK(mdp.writes_to(c4.cdm.base + 0x224).empty() && cdm.bind_pingpong(0) == BlockError::Unsupported);
  }
  // A DPU without a CDM.
  {
    const Catalog& none = *find_catalog(6, 3);
    RegisterModel mdp("mdp", kMdpLength);
    Cdm cdm(mdp, none);
    CHECK(cdm.enable(CdmSetup{find_format(FormatId::Nv12, false), 64, 64, CdmOutput::Hdmi, 0}) == BlockError::NoSuchBlock);
    CHECK(cdm.disable() == BlockError::NoSuchBlock && cdm.bind_pingpong(0) == BlockError::NoSuchBlock && mdp.accesses().empty());
  }
}

int main() {
  test_dst_format();
  test_output();
  test_qos_cdp_mux();
  test_cdm();
  if (g_failed != 0) {
    printf("QcomDisplayWbTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayWbTest: all passed\n");
  return 0;
}
