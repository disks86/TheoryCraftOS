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

// Host test of the sink side of the platform display (D15): detailed timing descriptors decoded into NvTegraMode values (field by field, sync
// polarity, the ones left out), the EDID walk over block 0 and a CTA block (preferred mode, duplicates, the HDMI and HDMI Forum blocks, SCDC and the
// TMDS limit, colour depth), the ELD built for the HDA codec (every byte), refused EDIDs (header, checksums, truncation at every length, every single
// bit flipped), the fail-safe mode, and the EDID read through the DPAUX block as I2C over AUX against tests/FakeNvTegraDpaux.hpp (the exact AUX requests
// with MOT and the stop, the pad switched to AUX, DEFER retries, a NACK).
//
// Run: tests/run_host_tests.sh NvTegraEdidTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraDisplayOutput.hpp"
#include "FakeNvTegraDpaux.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraAuxBridge.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEdid.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool ordered(const NvTegraMode& m) {
  return m.hdisplay > 0 && m.hdisplay < m.hsync_start + 1 && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal && m.vdisplay > 0 &&
         m.vdisplay <= m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal && m.clock_khz > 0;
}

void test_detailed_timing() {
  uint8_t d[18] = {};
  put_dtd(d, timing_1080p());
  NvTegraMode m;
  CHECK(decode_detailed_timing(ConstByteView(d, 18), &m));
  CHECK(m.clock_khz == 148500 && m.hdisplay == 1920 && m.hsync_start == 2008 && m.hsync_end == 2052 && m.htotal == 2200);
  CHECK(m.vdisplay == 1080 && m.vsync_start == 1084 && m.vsync_end == 1089 && m.vtotal == 1125);
  CHECK(!m.hsync_negative && !m.vsync_negative && !m.interlaced);
  CHECK(mode_refresh_millihz(m) == 60000);
  // 576p: negative syncs.
  put_dtd(d, timing_576p());
  CHECK(decode_detailed_timing(ConstByteView(d, 18), &m) && m.hsync_negative && m.vsync_negative && m.htotal == 864 && m.vtotal == 625);
  // A sync offset above 255 and a width above 255 use the high bits of byte 11.
  EdidTiming wide{300000, 2560, 300, 260, 100, 1440, 20, 17, 30};
  put_dtd(d, wide);
  CHECK(decode_detailed_timing(ConstByteView(d, 18), &m) && m.hsync_start == 2860 && m.hsync_end == 3120 && m.vsync_start == 1460 && m.vsync_end == 1477);
  // Left out: interlaced, a display descriptor, a sync outside the blanking, zero sizes, a short descriptor.
  EdidTiming i = timing_1080p();
  i.interlaced = true;
  put_dtd(d, i);
  CHECK(!decode_detailed_timing(ConstByteView(d, 18), &m));
  uint8_t display_descriptor[18] = {0, 0, 0, 0xFC};
  CHECK(!decode_detailed_timing(ConstByteView(display_descriptor, 18), &m));
  put_dtd(d, timing_1080p());
  d[3] = 50;   // hblank 50 < 88 + 44
  d[4] &= 0xF0;
  CHECK(!decode_detailed_timing(ConstByteView(d, 18), &m));
  put_dtd(d, timing_1080p());
  d[9] = 0;    // hsync width 0
  CHECK(!decode_detailed_timing(ConstByteView(d, 18), &m));
  put_dtd(d, timing_1080p());
  CHECK(!decode_detailed_timing(ConstByteView(d, 17), &m));
  // The fail-safe mode: 640x480 at 59.94 Hz, negative syncs.
  const NvTegraMode safe = failsafe_mode();
  CHECK(safe.hdisplay == 640 && safe.vdisplay == 480 && safe.htotal == 800 && safe.vtotal == 525 && safe.hsync_negative && safe.vsync_negative);
  CHECK(mode_refresh_millihz(safe) == 59940);
  CHECK(mode_refresh_millihz(NvTegraMode()) == 0);
}

EdidSpec hdmi_spec() {
  EdidSpec s;
  s.base = {timing_1080p(), timing_720p()};
  s.cta = true;
  s.hdmi = true;
  s.hf = true;
  s.scdc = true;
  s.max_tmds_5mhz = 120;   // 600 MHz
  s.audio = true;
  s.basic_audio = true;
  s.cta_timings = {timing_1080p(), timing_576p()};   // a duplicate and a new one
  return s;
}

void test_hdmi_sink() {
  const std::vector<uint8_t> edid = make_edid(hdmi_spec());
  NvTegraSinkInfo sink;
  CHECK(parse_sink(ConstByteView(edid.data(), edid.size()), false, &sink));
  CHECK(sink.mode_count == 3);
  CHECK(sink.modes[0].preferred && sink.modes[0].mode.hdisplay == 1920 && sink.modes[0].refresh_millihz == 60000);
  CHECK(!sink.modes[1].preferred && sink.modes[1].mode.hdisplay == 1280);
  CHECK(!sink.modes[2].preferred && sink.modes[2].mode.hdisplay == 720 && sink.modes[2].mode.vdisplay == 576 && sink.modes[2].refresh_millihz == 50000);
  CHECK(sink.hdmi && sink.scdc && sink.max_tmds_khz == 600000 && sink.audio && sink.bpc == 8);
  // ELD (HDA 7.3.3.34.1): version 2, 8 words of baseline block, CEA revision 3 with a 10-byte name, one SAD, HDMI, speakers, the vendor and product,
  // the name and the SAD.
  CHECK(sink.eld_size == 36);
  CHECK(sink.eld[0] == 0x10 && sink.eld[1] == 0 && sink.eld[2] == 8 && sink.eld[3] == 0);
  CHECK(sink.eld[4] == (3 << 5 | 10) && sink.eld[5] == (1 << 4) && sink.eld[6] == 0 && sink.eld[7] == 0x01);
  for (int i = 8; i < 16; ++i) CHECK(sink.eld[i] == 0);
  CHECK(sink.eld[16] == 0x10 && sink.eld[17] == 0xAC && sink.eld[18] == 0x34 && sink.eld[19] == 0x12);
  CHECK(memcmp(&sink.eld[20], "TEGRA TEST", 10) == 0);
  CHECK(sink.eld[30] == 0x09 && sink.eld[31] == 0x07 && sink.eld[32] == 0x07);
  for (uint32_t i = 33; i < kSinkEldBytes; ++i) CHECK(sink.eld[i] == 0);
  // On a DisplayPort connector the ELD says so (Conn_Type 1).
  NvTegraSinkInfo dp;
  CHECK(parse_sink(ConstByteView(edid.data(), edid.size()), true, &dp) && dp.eld[5] == (1 << 4 | 1 << 2));
}

void test_dvi_and_depth() {
  EdidSpec s;
  s.base = {timing_1080p()};
  s.bpc = 6;
  std::vector<uint8_t> edid = make_edid(s);
  NvTegraSinkInfo sink;
  CHECK(parse_sink(ConstByteView(edid.data(), edid.size()), false, &sink));
  CHECK(sink.mode_count == 1 && sink.modes[0].preferred && !sink.hdmi && !sink.scdc && !sink.audio && sink.eld_size == 0 && sink.bpc == 6);
  // A CTA block with audio but no HDMI block: a DVI sink gets no audio, a DP one does.
  EdidSpec a;
  a.base = {timing_720p()};
  a.cta = true;
  a.audio = true;
  edid = make_edid(a);
  CHECK(parse_sink(ConstByteView(edid.data(), edid.size()), false, &sink) && !sink.audio && sink.eld_size == 0);
  CHECK(parse_sink(ConstByteView(edid.data(), edid.size()), true, &sink) && sink.audio && sink.eld_size != 0);
  // HF-VSDB without SCDC.
  EdidSpec h = hdmi_spec();
  h.scdc = false;
  edid = make_edid(h);
  CHECK(parse_sink(ConstByteView(edid.data(), edid.size()), false, &sink) && sink.hdmi && !sink.scdc);
}

void test_refused() {
  std::vector<uint8_t> edid = make_edid(hdmi_spec());
  NvTegraSinkInfo sink;
  std::vector<uint8_t> bad = edid;
  bad[1] = 0;   // header
  CHECK(!parse_sink(ConstByteView(bad.data(), bad.size()), false, &sink) && sink.mode_count == 0);
  bad = edid;
  bad[60] ^= 1;   // block 0 checksum
  CHECK(!parse_sink(ConstByteView(bad.data(), bad.size()), false, &sink));
  bad = edid;
  bad[200] ^= 1;   // the CTA block's checksum: block 0 alone
  CHECK(parse_sink(ConstByteView(bad.data(), bad.size()), false, &sink) && sink.mode_count == 2 && !sink.hdmi && !sink.audio);
  // A data block whose length runs past the collection: the rest of the collection is not read (the HDMI block after it is not seen).
  bad = edid;
  bad[128 + 4] = 1 << 5 | 31;
  checksum(&bad[128]);
  CHECK(parse_sink(ConstByteView(bad.data(), bad.size()), false, &sink) && !sink.hdmi);
  // Every truncation: below 128 bytes nothing, from 128 on block 0 at least.
  for (uint32_t n = 0; n < edid.size(); ++n) {
    const bool ok = parse_sink(ConstByteView(edid.data(), n), false, &sink);
    CHECK(ok == (n >= 128));
    if (ok) CHECK(sink.mode_count >= 2);
  }
  // Every single bit flipped: no crash, and what is accepted is ordered.
  for (uint32_t bit = 0; bit < edid.size() * 8; ++bit) {
    std::vector<uint8_t> f = edid;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (!parse_sink(ConstByteView(f.data(), f.size()), bit % 2 == 0, &sink)) continue;
    CHECK(sink.mode_count <= kSinkMaxModes && sink.eld_size <= kSinkEldBytes);
    for (uint32_t m = 0; m < sink.mode_count; ++m) CHECK(ordered(sink.modes[m].mode));
  }
}

struct AuxBoard {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeNvTegraDpaux model{&log};
  driver::PlatformDevice node;
  NvTegraDpaux aux;
  AuxBoard() {
    node = FakePlatformBus::make("dpaux@545c0000", "nvidia,tegra210-dpaux");
    FakePlatformBus::add_range(node, "", 0x545c0000, 0x200);
    model.set_power(true, true);
    NvTegraDpaux::Config c;
    c.device = &node;
    c.soc = soc_info(NvTegraSoc::Tegra210);
    c.registers = &model;
    c.time = &time;
    (void)aux.initialize(c);
  }
};

void test_i2c_over_aux() {
  AuxBoard b;
  CHECK(b.aux.start() == 0 && b.aux.pad_mode() == NvTegraDpauxPadMode::I2c);
  const std::vector<uint8_t> edid = make_edid(hdmi_spec());
  for (uint32_t i = 0; i < 256; ++i) b.model.edid[i] = edid[i];
  NvTegraDpauxDdc ddc(b.aux, b.time);
  DmaArena arena(1u << 20);
  ByteBuffer out(arena);
  b.model.transactions.clear();
  CHECK(i2c_edid::read(ddc, &out));
  CHECK(out.size() == 256 && memcmp(out.view().data(), edid.data(), 256) == 0);
  CHECK(b.aux.pad_mode() == NvTegraDpauxPadMode::Aux && b.aux.pad_powered());
  // Block 0: the offset written with MOT (MOT_WR 4, one byte), 8 reads of 16 bytes with MOT (MOT_RD 5), the stop (I2C_RD 1, address only).
  const auto& t = b.model.transactions;
  CHECK(t.size() >= 10);
  if (t.size() >= 10) {
    CHECK(t[0].command == 4 && t[0].address == 0x50 && t[0].length == 1 && !t[0].address_only);
    for (int i = 1; i <= 8; ++i) CHECK(t[i].command == 5 && t[i].address == 0x50 && t[i].length == 16);
    CHECK(t[9].command == 1 && t[9].address_only);
  }
  CHECK(ddc.retries() == 0);
  // DEFER replies are retried 500 us apart.
  b.model.defers = 3;
  const uint64_t before = b.time.now_us();
  CHECK(i2c_edid::read(ddc, &out) && out.size() == 256 && ddc.retries() == 3 && b.time.now_us() - before >= 3 * kAuxBridgeRetryUs);
  // A NACK ends the transfer with the stop.
  b.model.transactions.clear();
  b.model.nacks = 1;
  II2cBus::Message m;
  uint8_t byte = 0;
  m.address = 0x50;
  m.data = ByteView(&byte, 1);
  CHECK(!ddc.transfer(ArrayView<II2cBus::Message>(&m, 1)));
  CHECK(b.model.transactions.size() == 2 && b.model.transactions.back().address_only && b.model.transactions.back().command == 0);
  // Nothing at the address (I2C NACK from the model).
  m.address = 0x37;
  CHECK(!ddc.transfer(ArrayView<II2cBus::Message>(&m, 1)));
  CHECK(!ddc.transfer(ArrayView<II2cBus::Message>()));
  // A stopped block refuses (and the pad cannot be switched).
  b.aux.stop();
  CHECK(!ddc.transfer(ArrayView<II2cBus::Message>(&m, 1)));
  // The SOR's AUX channel: the pad in AUX mode and powered, then powered down; the DPCD reads go to the block.
  AuxBoard c;
  CHECK(c.aux.start() == 0);
  NvTegraSorAuxChannel channel(c.aux);
  CHECK(channel.aux_enable() == 0 && c.aux.pad_mode() == NvTegraDpauxPadMode::Aux && c.aux.pad_powered());
  c.model.dpcd[0] = 0x12;
  uint8_t rev = 0;
  CHECK(channel.dpcd_read(0, ByteView(&rev, 1)) && rev == 0x12);
  channel.aux_disable();
  CHECK(!c.aux.pad_powered());
  CHECK(c.model.violations.empty() && b.model.violations.empty());
}

}  // namespace

int main() {
  test_detailed_timing();
  test_hdmi_sink();
  test_dvi_and_depth();
  test_refused();
  test_i2c_over_aux();
  if (g_failed) {
    printf("NvTegraEdidTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("NvTegraEdidTest: all checks passed\n");
  return 0;
}
