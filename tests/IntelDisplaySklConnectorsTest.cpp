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


// The connector list and the EDID reading of IntelDisplaySklConnectors (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.4, 8.6.6,
// 12.16.1) and the mode-set plan of IntelDisplaySklOutput (12.1, 12.5): connectors from VBT children (names, one per port, DSI and
// analog left out), the default pin pairs, detailed timings with their polarities and the preferred one, CTA blocks with the HDMI and
// HF vendor blocks, CTA-861 formats by VIC and DisplayID type I / VII timings; truncated and bit-flipped EDIDs never read out of bounds; HDMI/DVI/DP plans (TMDS limits, scrambling, the lowest
// DP link that carries the mode, the eDP rate table, transcoder EDP for port A below version 12) and the refusals.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplaySklDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOutput.hpp"

using namespace hardware::intel_display_skl;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}
DisplayInfo skl() { return info_for(0x1912, 9); }
DisplayInfo icl() { return info_for(0x8A52, 11); }
DisplayInfo tgl() { return info_for(0x9A49, 12); }

VbtChild child(uint8_t port, uint16_t type, uint8_t pin = 0, uint8_t aux = kNoPort) {
  VbtChild c;
  c.port = port;
  c.device_type = type;
  c.gmbus_pin = pin;
  c.aux_channel = aux;
  return c;
}
constexpr uint16_t kHdmi = kDeviceTypeTmds, kDvi = kDeviceTypeTmds | kDeviceTypeNotHdmi, kDp = kDeviceTypeDisplayPort;
constexpr uint16_t kEdp = kDeviceTypeDisplayPort | kDeviceTypeInternal, kDpDual = kDeviceTypeDisplayPort | kDeviceTypeTmds;

void test_connectors() {
  const DisplayInfo info = tgl();
  VbtChild children[7] = {child(kPortA, kEdp, 0, kPortA), child(kPortB, kHdmi, 2), child(3, kDpDual, 9, 3), child(4, kDp, 0, 4),
                          child(kPortB, kDp),   // a second child on port B: left out
                          child(5, 0),           // no device type a DDI drives
                          child(kNoPort, kHdmi)};
  children[3].dsi = false;
  SklConnector out[8];
  const uint32_t n = skl_build_connectors(info, PchType::Tgp, ArrayView<const VbtChild>(children, 7), ArrayView<SklConnector>(out, 8));
  CHECK(n == 4);
  CHECK(out[0].kind == SklOutputKind::Edp && out[0].type == hardware::ConnectorType::Internal && out[0].aux_channel == kPortA);
  CHECK(out[1].kind == SklOutputKind::Hdmi && out[1].gmbus_pin == 2 && out[1].name[0] == 'H' && out[1].name[5] == '1' && out[1].tc == 0xFF);
  CHECK(out[2].kind == SklOutputKind::Dp && out[2].dual_mode && out[2].tc == 0 && out[2].is_dp() && out[2].dp_max_lanes == 4);
  CHECK(out[3].kind == SklOutputKind::Dp && !out[3].dual_mode && out[3].tc == 1);
  CHECK(out[2].name[0] == 'D' && out[2].name[1] == 'P' && out[2].name[3] == '1' && out[3].name[3] == '2');
  // A DSI child, and a port the part does not have.
  VbtChild dsi = child(kPortA, kEdp);
  dsi.dsi = true;
  VbtChild far = child(kPortI, kDp);
  VbtChild more[2] = {dsi, far};
  CHECK(skl_build_connectors(icl(), PchType::Icp, ArrayView<const VbtChild>(more, 2), ArrayView<SklConnector>(out, 8)) == 0);   // ICL: A-F
  // A full output array stops the walk.
  CHECK(skl_build_connectors(info, PchType::Tgp, ArrayView<const VbtChild>(children, 7), ArrayView<SklConnector>(out, 2)) == 2);
  // DVI.
  VbtChild dvi = child(kPortB, kDvi, 2);
  CHECK(skl_build_connectors(icl(), PchType::Icp, ArrayView<const VbtChild>(&dvi, 1), ArrayView<SklConnector>(out, 8)) == 1 &&
        out[0].kind == SklOutputKind::Dvi && out[0].type == hardware::ConnectorType::Dvi);
  // 12.5.7: an LSPCON child (DP++ or HDMI with the flag) is an HDMI connector the DDI drives as DP, with its AUX channel and no TMDS
  // fallback; the HDMI and DP numbering counts it as HDMI. The flag on an eDP child means nothing.
  VbtChild lspcon[4] = {child(kPortB, kDpDual, 2), child(kPortC, kHdmi, 4, kPortC), child(kPortD, kDp, 0, kPortD), child(kPortA, kEdp, 0, kPortA)};
  lspcon[0].lspcon = lspcon[1].lspcon = lspcon[3].lspcon = true;
  CHECK(skl_build_connectors(skl(), PchType::Spt, ArrayView<const VbtChild>(lspcon, 4), ArrayView<SklConnector>(out, 8)) == 4);
  CHECK(out[0].lspcon && out[0].kind == SklOutputKind::Dp && !out[0].dual_mode && out[0].is_dp() && out[0].type == hardware::ConnectorType::Hdmi);
  CHECK(out[0].name[0] == 'H' && out[0].name[5] == '1' && out[0].aux_channel == kPortB);
  CHECK(out[1].lspcon && out[1].kind == SklOutputKind::Dp && out[1].type == hardware::ConnectorType::Hdmi && out[1].name[5] == '2');
  CHECK(!out[2].lspcon && out[2].type == hardware::ConnectorType::DisplayPort && out[2].name[0] == 'D' && out[2].name[3] == '1');
  CHECK(!out[3].lspcon && out[3].kind == SklOutputKind::Edp);
}

void test_default_pins() {
  CHECK(skl_default_gmbus_pin(skl(), PchType::Spt, kPortB) == 5 && skl_default_gmbus_pin(skl(), PchType::Spt, kPortC) == 4 &&
        skl_default_gmbus_pin(skl(), PchType::Spt, kPortD) == 6 && skl_default_gmbus_pin(skl(), PchType::Spt, kPortA) == 0);
  CHECK(skl_default_gmbus_pin(skl(), PchType::Cnp, kPortB) == 1 && skl_default_gmbus_pin(skl(), PchType::Cnp, kPortD) == 4);
  CHECK(skl_default_gmbus_pin(icl(), PchType::Icp, kPortA) == 1 && skl_default_gmbus_pin(icl(), PchType::Icp, kPortB) == 2);
  CHECK(skl_default_gmbus_pin(tgl(), PchType::Tgp, 3) == 9 && skl_default_gmbus_pin(tgl(), PchType::Tgp, 8) == 14);
  const DisplayInfo mtl = info_for(0x7D41, 14);
  CHECK(skl_default_gmbus_pin(mtl, PchType::Mtl, kPortA) == 1 && skl_default_gmbus_pin(mtl, PchType::Mtl, kPortB) == 2);
  const DisplayInfo glk = info_for(0x3185, 9);
  CHECK(skl_default_gmbus_pin(glk, PchType::None, kPortB) == 1 && skl_default_gmbus_pin(glk, PchType::None, kPortC) == 2 &&
        skl_default_gmbus_pin(glk, PchType::None, kPortA) == 0);
}

uint32_t timings_of(const std::vector<uint8_t>& e, SklEdidTiming* out, uint32_t cap, uint32_t* preferred) {
  return skl_edid_timings(ConstByteView(e.data(), e.size()), ArrayView<SklEdidTiming>(out, cap), preferred);
}

void test_edid_timings() {
  const std::vector<uint8_t> e = drivertest::monitor_edid(true);
  SklEdidTiming t[8];
  uint32_t preferred = 0;
  CHECK(timings_of(e, t, 8, &preferred) == 2 && preferred == 0);
  const ModeTiming& m = t[0].mode;
  CHECK(m.clock_khz == 148500 && m.hdisplay == 1920 && m.htotal == 2200 && m.hsync_start == 2008 && m.hsync_end == 2052);
  CHECK(m.vdisplay == 1080 && m.vtotal == 1125 && m.vsync_start == 1084 && m.vsync_end == 1089);
  CHECK(t[0].hsync_high && t[0].vsync_high && skl_refresh_millihz(m) == 60000);
  CHECK(t[1].mode.hdisplay == 1280 && t[1].mode.vdisplay == 720 && t[1].mode.clock_khz == 74250);
  // A capacity of one: the first only.
  CHECK(timings_of(e, t, 1, &preferred) == 1);
  // Negative polarities.
  std::vector<uint8_t> neg = e;
  neg[54 + 17] = 0x18;
  CHECK(timings_of(neg, t, 8, &preferred) == 2 && !t[0].hsync_high && !t[0].vsync_high);
  // Interlaced and stereo descriptors are left out.
  std::vector<uint8_t> inter = e;
  inter[54 + 17] |= 0x80;
  CHECK(timings_of(inter, t, 8, &preferred) == 1 && preferred == 0xFFFFFFFFu && t[0].mode.hdisplay == 1280);
  std::vector<uint8_t> stereo = e;
  stereo[54 + 17] |= 0x20;
  CHECK(timings_of(stereo, t, 8, &preferred) == 1);
  // Truncated: under one block nothing; one block only the base timings.
  for (size_t n = 0; n < e.size(); n += 7) {
    const std::vector<uint8_t> cut(e.begin(), e.begin() + long(n));
    const uint32_t count = timings_of(cut, t, 8, &preferred);
    CHECK(count <= 2);
    if (n < 128) CHECK(count == 0);
    if (n >= 128 && n < 256) CHECK(count == 1);
  }
  // Every single bit flipped: decodes or not, never past the data, the count bounded.
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = e;
      f[byte] ^= uint8_t(1u << bit);
      const uint32_t count = timings_of(f, t, 8, &preferred);
      CHECK(count <= 8 && (preferred == 0xFFFFFFFFu || preferred < count));
      (void)skl_edid_hdmi(ConstByteView(f.data(), f.size()));
    }
  }
  // The CTA detailed-timing offset pointing past the block, or into the data block collection.
  std::vector<uint8_t> bad = e;
  bad[128 + 2] = 0xFF;
  CHECK(timings_of(bad, t, 8, &preferred) == 1);
  bad[128 + 2] = 0;   // no data blocks, no timings
  CHECK(timings_of(bad, t, 8, &preferred) == 1);
}

void test_edid_hdmi() {
  const std::vector<uint8_t> e = drivertest::monitor_edid(true);
  SklHdmiSink h = skl_edid_hdmi(ConstByteView(e.data(), e.size()));
  CHECK(h.hdmi && !h.scdc && h.max_tmds_khz == 0);
  const std::vector<uint8_t> dvi = drivertest::monitor_edid(false);
  h = skl_edid_hdmi(ConstByteView(dvi.data(), dvi.size()));
  CHECK(!h.hdmi && !h.scdc);
  // An HF-VSDB (C4-5D-D8): Max_TMDS_Character_Rate 120 (600 MHz), SCDC_Present.
  std::vector<uint8_t> hf = e;
  uint8_t* x = &hf[128];
  const uint8_t block[] = {0x67, 0xD8, 0x5D, 0xC4, 0x01, 120, 0x80, 0x00};
  const uint8_t at = x[2];
  for (size_t i = 0; i < sizeof(block); ++i) x[at + i] = block[i];
  x[2] = uint8_t(at + sizeof(block));
  const uint8_t dtd[18] = {0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28, 0x55, 0x00, 0xC4, 0x8E, 0x21, 0x00, 0x00, 0x1E};
  for (size_t i = 0; i < 18; ++i) x[x[2] + i] = dtd[i];
  drivertest::edid_checksum(hf, 1);
  h = skl_edid_hdmi(ConstByteView(hf.data(), hf.size()));
  CHECK(h.hdmi && h.scdc && h.max_tmds_khz == 600000);
  // A data block running past the collection is not read.
  std::vector<uint8_t> over = e;
  over[128 + 4] = 0x7F;   // vendor block of 31 bytes in a 6-byte collection
  h = skl_edid_hdmi(ConstByteView(over.data(), over.size()));
  CHECK(!h.hdmi);
  // Only a base block.
  h = skl_edid_hdmi(ConstByteView(e.data(), 128));
  CHECK(!h.hdmi);
  h = skl_edid_hdmi(ConstByteView(e.data(), 0));
  CHECK(!h.hdmi);
}

// ------------------------------------------------------------------ CTA-861 formats and DisplayID timings

void test_cta_vics() {
  SklEdidTiming t;
  // VIC 97, 3840x2160p60: 594 MHz, H 3840 + 176 + 88 (4400), V 2160 + 8 + 10 (2250), positive syncs.
  CHECK(skl_cta_vic_timing(97, &t) && t.source == SklTimingSource::Vic && t.vic == 97);
  CHECK(t.mode.clock_khz == 594000 && t.mode.hdisplay == 3840 && t.mode.hsync_start == 4016 && t.mode.hsync_end == 4104 && t.mode.htotal == 4400);
  CHECK(t.mode.vdisplay == 2160 && t.mode.vsync_start == 2168 && t.mode.vsync_end == 2178 && t.mode.vtotal == 2250);
  CHECK(t.mode.hblank_start == 3840 && t.mode.hblank_end == 4400 && t.mode.vblank_start == 2160 && t.mode.vblank_end == 2250);
  CHECK(t.hsync_high && t.vsync_high && skl_refresh_millihz(t.mode) == 60000);
  // VIC 1, 640x480p59.94: 25.175 MHz, negative syncs.
  CHECK(skl_cta_vic_timing(1, &t) && t.mode.clock_khz == 25175 && t.mode.hsync_start == 656 && t.mode.hsync_end == 752 && t.mode.htotal == 800);
  CHECK(t.mode.vsync_start == 490 && t.mode.vsync_end == 492 && t.mode.vtotal == 525 && !t.hsync_high && !t.vsync_high);
  CHECK(skl_refresh_millihz(t.mode) == 59940);
  // VIC 118 (3840x2160p120) and VIC 201 (7680x4320p120) are beyond any DTD.
  CHECK(skl_cta_vic_timing(118, &t) && t.mode.clock_khz == 1188000 && skl_refresh_millihz(t.mode) == 120000);
  CHECK(skl_cta_vic_timing(201, &t) && t.mode.hdisplay == 7680 && t.mode.vtotal == 4500 && t.mode.clock_khz == 4752000);
  CHECK(skl_cta_vic_timing(98, &t) && t.mode.hdisplay == 4096 && t.mode.htotal == 5500 && skl_refresh_millihz(t.mode) == 24000);
  // Two codes of one timing (16:9 and 64:27) give the same mode.
  SklEdidTiming wide;
  CHECK(skl_cta_vic_timing(16, &t) && skl_cta_vic_timing(76, &wide) && t.mode == wide.mode);
  // Reserved, interlaced (5, 20, 39) and pixel-doubled interlaced codes: none.
  for (const uint8_t vic : {uint8_t(0), uint8_t(5), uint8_t(6), uint8_t(20), uint8_t(39), uint8_t(128), uint8_t(192), uint8_t(220), uint8_t(255)})
    CHECK(!skl_cta_vic_timing(vic, &t));
  // Every format of the table: blanking around the sync, a rate of 24 to 240 Hz.
  uint32_t formats = 0;
  for (uint32_t vic = 0; vic < 256; ++vic) {
    if (!skl_cta_vic_timing(uint8_t(vic), &t)) continue;
    ++formats;
    const ModeTiming& m = t.mode;
    CHECK(m.hdisplay < m.hsync_start && m.hsync_start < m.hsync_end && m.hsync_end < m.htotal);
    CHECK(m.vdisplay < m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end < m.vtotal);
    const uint32_t hz = skl_refresh_millihz(m);
    CHECK(hz >= 23900 && hz <= 240100);
  }
  CHECK(formats == 129);   // VICs 1-127 and 193-219 less the interlaced and pixel-repeated interlaced ones
}

using drivertest::add_displayid;
using drivertest::did_timing;

std::vector<uint8_t> concat(std::vector<uint8_t> a, const std::vector<uint8_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// 5120x2880 at 60 Hz (938.25 MHz, CVT reduced blanking) and a type VII 7680x4320 at 60 Hz (2,200,000 kHz).
const std::vector<uint8_t> k5k = did_timing(93825, 0x80 | 0x03, 5120, 160, 48, 32, 2880, 82, 3, 5);
const std::vector<uint8_t> k8k = did_timing(2200000, 0x80, 7680, 320, 48, 32, 4320, 263, 3, 5, false, true);

void test_cta_video_blocks() {
  // The HDMI EDID with a video data block: 16 native (the 1080p DTD again), 97, 118, 5 (interlaced), 128 (reserved), 200.
  std::vector<uint8_t> e = drivertest::monitor_edid(true);
  uint8_t* x = &e[128];
  const uint8_t vdb[] = {0x46, 0x90, 97, 118, 5, 0x80, 200};
  // The collection: the VDB, then the HDMI vendor block, then the 720p DTD.
  const uint8_t vsdb[] = {0x65, 0x03, 0x0C, 0x00, 0x10, 0x00};
  for (size_t i = 4; i < 127; ++i) x[i] = 0;
  size_t n = 4;
  for (const uint8_t b : vdb) x[n++] = b;
  for (const uint8_t b : vsdb) x[n++] = b;
  x[2] = uint8_t(n);
  for (size_t i = 0; i < 18; ++i) x[n + i] = drivertest::kDtd720p[i];
  drivertest::edid_checksum(e, 1);
  SklEdidTiming t[16];
  uint32_t preferred = 0;
  CHECK(timings_of(e, t, 16, &preferred) == 5 && preferred == 0);
  CHECK(t[0].source == SklTimingSource::Dtd && t[0].mode.hdisplay == 1920 && t[1].mode.hdisplay == 1280 && t[1].source == SklTimingSource::Dtd);
  CHECK(t[2].source == SklTimingSource::Vic && t[2].vic == 97 && t[3].vic == 118 && t[4].vic == 200 && t[4].mode.hdisplay == 7680);
  CHECK(skl_edid_hdmi(ConstByteView(e.data(), e.size())).hdmi);   // the vendor block is still found after the VDB
  // Without the base DTD (a display descriptor in its place) the native VIC is the preferred one; it is listed after the CTA DTD.
  std::vector<uint8_t> nodtd = e;
  nodtd[54] = nodtd[55] = 0, nodtd[57] = 0xFC;
  drivertest::edid_checksum(nodtd, 0);
  CHECK(timings_of(nodtd, t, 16, &preferred) == 5 && preferred == 1 && t[1].vic == 16 && t[0].mode.hdisplay == 1280);
  // CTA revision 1/2 extensions have no data blocks.
  std::vector<uint8_t> rev2 = e;
  rev2[129] = 2;
  CHECK(timings_of(rev2, t, 16, &preferred) == 2);
  // A DTD offset of 1-3 (inside the header): no data blocks, no DTDs.
  std::vector<uint8_t> low = e;
  low[130] = 2;
  CHECK(timings_of(low, t, 16, &preferred) == 1);
  // The list stops at its capacity; the timings kept are the first ones.
  CHECK(timings_of(e, t, 3, &preferred) == 3 && t[2].vic == 97 && preferred == 0);
  // A video data block running past the collection is not read.
  std::vector<uint8_t> over = e;
  over[132] = 0x5F;
  CHECK(timings_of(over, t, 16, &preferred) == 2);
}

void test_displayid() {
  SklEdidTiming t;
  bool preferred = false;
  // Type I: 5120x2880, 938.25 MHz, H total 5280 with the sync 48 after the active area and 32 wide, positive H, negative V.
  CHECK(skl_displayid_timing(ConstByteView(k5k.data(), k5k.size()), false, 0, &t, &preferred) && preferred);
  CHECK(t.source == SklTimingSource::DisplayId && t.mode.clock_khz == 938250 && t.mode.hdisplay == 5120 && t.mode.htotal == 5280);
  CHECK(t.mode.hsync_start == 5168 && t.mode.hsync_end == 5200 && t.mode.vdisplay == 2880 && t.mode.vtotal == 2962);
  CHECK(t.mode.vsync_start == 2883 && t.mode.vsync_end == 2888 && t.hsync_high && !t.vsync_high && t.mode.hblank_end == 5280);
  // Type VII: the clock in kHz; bit 7 is "preferred" below block revision 2 and 4:2:0 support from it.
  CHECK(skl_displayid_timing(ConstByteView(k8k.data(), k8k.size()), true, 0, &t, &preferred) && preferred && t.mode.clock_khz == 2200000);
  CHECK(!t.hsync_high && t.vsync_high && t.mode.htotal == 8000 && t.mode.vtotal == 4583);
  CHECK(skl_displayid_timing(ConstByteView(k8k.data(), k8k.size()), true, 2, &t, &preferred) && !preferred);
  // Interlaced, stereo only, a sync past the blank, a short descriptor: none.
  std::vector<uint8_t> d = k5k;
  d[3] |= 0x10;
  CHECK(!skl_displayid_timing(ConstByteView(d.data(), d.size()), false, 0, &t, &preferred));
  d = k5k, d[3] |= 0x20;
  CHECK(!skl_displayid_timing(ConstByteView(d.data(), d.size()), false, 0, &t, &preferred));
  d = k5k, d[3] |= 0x40;   // mono or stereo: fine
  CHECK(skl_displayid_timing(ConstByteView(d.data(), d.size()), false, 0, &t, &preferred));
  d = did_timing(93825, 0, 5120, 60, 48, 32, 2880, 82, 3, 5);
  CHECK(!skl_displayid_timing(ConstByteView(d.data(), d.size()), false, 0, &t, &preferred));
  CHECK(!skl_displayid_timing(ConstByteView(k5k.data(), 19), false, 0, &t, &preferred));
  // The largest values: no wrap.
  d.assign(20, 0xFF);
  d[3] = 0;
  CHECK(!skl_displayid_timing(ConstByteView(d.data(), d.size()), false, 0, &t, &preferred));   // front porch + sync > blank
  d[8] = 0, d[9] = 0, d[10] = 0, d[11] = 0, d[16] = 0, d[17] = 0, d[18] = 0, d[19] = 0;
  CHECK(skl_displayid_timing(ConstByteView(d.data(), d.size()), false, 0, &t, &preferred) && t.mode.clock_khz == 167772160u &&
        t.mode.htotal == 131072u && t.mode.hsync_end == 65538u);
}

// The HDMI EDID with a DisplayID 1.3 section (5K type I, an interlaced and a stereo one) and a 2.0 section (8K type VII and a CTA
// block naming VIC 97).
std::vector<uint8_t> displayid_edid() {
  std::vector<uint8_t> e = drivertest::monitor_edid(true);
  std::vector<uint8_t> inter = k5k, stereo = k5k;
  inter[3] = 0x10, stereo[3] = 0x20;
  add_displayid(e, 0x13, {{0x03, 0x00, concat(concat(k5k, inter), stereo)}});
  add_displayid(e, 0x20, {{0x22, 0x00, k8k}, {0x81, 0x00, {0x41, 97}}});
  return e;
}

void test_displayid_edid() {
  const std::vector<uint8_t> e = displayid_edid();
  CHECK(e.size() == 512 && e[126] == 3);
  SklEdidTiming t[16];
  uint32_t preferred = 0;
  CHECK(timings_of(e, t, 16, &preferred) == 5 && preferred == 0);
  CHECK(t[2].source == SklTimingSource::DisplayId && t[2].mode.hdisplay == 5120 && t[3].mode.hdisplay == 7680);
  CHECK(t[4].source == SklTimingSource::Vic && t[4].vic == 97);
  // No base DTD: the first DisplayID timing marked preferred wins over the native VIC.
  std::vector<uint8_t> nodtd = e;
  nodtd[54] = nodtd[55] = 0, nodtd[57] = 0xFC;
  drivertest::edid_checksum(nodtd, 0);
  CHECK(timings_of(nodtd, t, 16, &preferred) == 4 && preferred == 1 && t[1].mode.hdisplay == 5120);
  // A section with a bad checksum is skipped whole; the other one still counts.
  std::vector<uint8_t> bad = e;
  bad[256 + 10] ^= 1;
  CHECK(timings_of(bad, t, 16, &preferred) == 4 && t[2].mode.hdisplay == 7680);
  // Version 1.x has no type VII and 2.x no type I (another block of that tag).
  std::vector<uint8_t> swapped = drivertest::monitor_edid(true);
  add_displayid(swapped, 0x20, {{0x03, 0x00, k5k}});
  add_displayid(swapped, 0x12, {{0x22, 0x00, k8k}});
  CHECK(timings_of(swapped, t, 16, &preferred) == 2);
  // An unknown structure version, a length that is not a multiple of 20, a block that runs past its section, a section too long
  // for the block: nothing.
  std::vector<uint8_t> odd = drivertest::monitor_edid(true);
  add_displayid(odd, 0x30, {{0x22, 0x00, k8k}});
  add_displayid(odd, 0x20, {{0x22, 0x00, std::vector<uint8_t>(k8k.begin(), k8k.end() - 1)}});
  CHECK(timings_of(odd, t, 16, &preferred) == 2);
  std::vector<uint8_t> past = drivertest::monitor_edid(true);
  add_displayid(past, 0x13, {{0x03, 0x00, k5k}});
  past[256 + 7] = 40;   // the block claims 40 bytes in a 23-byte payload
  uint8_t sum = 0;
  for (size_t i = 1; i < 5u + past[258]; ++i) sum = uint8_t(sum + past[256 + i]);
  past[256 + 5u + past[258]] = uint8_t(0 - sum);
  CHECK(timings_of(past, t, 16, &preferred) == 2);
  std::vector<uint8_t> big = e;
  big[256 + 2] = 122;
  CHECK(timings_of(big, t, 16, &preferred) == 4);
  // A capacity of 3: the DTDs and the 5K timing.
  CHECK(timings_of(e, t, 3, &preferred) == 3 && t[2].mode.hdisplay == 5120);
  // Truncated at every length: the count only grows with the bytes given, never past the data.
  uint32_t last = 0;
  for (size_t n = 0; n <= e.size(); ++n) {
    const std::vector<uint8_t> cut(e.begin(), e.begin() + long(n));
    const uint32_t count = timings_of(cut, t, 16, &preferred);
    CHECK(count >= last && count <= 5 && (preferred == 0xFFFFFFFFu || preferred < count));
    last = count;
  }
  CHECK(last == 5);
  // Every single bit flipped: each timing that comes out is well formed.
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = e;
      f[byte] ^= uint8_t(1u << bit);
      const uint32_t count = timings_of(f, t, 16, &preferred);
      CHECK(count <= 16 && (preferred == 0xFFFFFFFFu || preferred < count));
      for (uint32_t i = 0; i < count; ++i) {
        const ModeTiming& m = t[i].mode;
        CHECK(m.hdisplay != 0 && m.vdisplay != 0 && m.clock_khz != 0 && m.hsync_end <= m.htotal && m.vsync_end <= m.vtotal);
      }
    }
  }
}

// eDP MSO: the VESA DisplayID block (tag 0x7E, OUI 3A-02-92, data structure type, the MSO byte) and the segment/full timings.
std::vector<uint8_t> mso_edid(uint8_t mso_byte, uint8_t version = 0x20) {
  std::vector<uint8_t> e = drivertest::monitor_edid(true);
  add_displayid(e, version, {{0x7E, 0x00, {0x3A, 0x02, 0x92, 0x00, mso_byte}}});
  return e;
}

SklEdidMso mso_of(const std::vector<uint8_t>& e) { return skl_edid_mso(ConstByteView(e.data(), e.size())); }

void test_edid_mso() {
  // Mode 1 (two or four links) with 4 pixels overlap; mode 2 (four links) with none; 3 reserved; an overlap above 8 limited to 8.
  SklEdidMso m = mso_of(mso_edid(0x24));
  CHECK(m.streams == 2 && m.overlap == 4);
  m = mso_of(mso_edid(0x40));
  CHECK(m.streams == 4 && m.overlap == 0);
  m = mso_of(mso_edid(0x65));
  CHECK(m.streams == 0 && m.overlap == 0);
  m = mso_of(mso_edid(0x2C));
  CHECK(m.streams == 2 && m.overlap == 8);
  // Mode 0: no MSO. A DisplayID 1.x section, another OUI, a short block, a bad checksum, no extension: nothing.
  CHECK(mso_of(mso_edid(0x04)).streams == 0);
  CHECK(mso_of(mso_edid(0x24, 0x13)).streams == 0);
  std::vector<uint8_t> other = drivertest::monitor_edid(true);
  add_displayid(other, 0x20, {{0x7E, 0x00, {0x00, 0x1B, 0x21, 0x00, 0x24}}});
  CHECK(mso_of(other).streams == 0);
  std::vector<uint8_t> shorter = drivertest::monitor_edid(true);
  add_displayid(shorter, 0x20, {{0x7E, 0x00, {0x3A, 0x02, 0x92, 0x00}}});
  CHECK(mso_of(shorter).streams == 0);
  std::vector<uint8_t> bad = mso_edid(0x24);
  bad[bad.size() - 128 + 12] ^= 0x10;   // still mode 1, but the section checksum fails
  CHECK(mso_of(bad).streams == 0);
  CHECK(mso_of(drivertest::monitor_edid(true)).streams == 0);
  // After a timing block of the same section.
  std::vector<uint8_t> after = drivertest::monitor_edid(true);
  add_displayid(after, 0x20, {{0x22, 0x00, k8k}, {0x7E, 0x00, {0x3A, 0x02, 0x92, 0x00, 0x42}}});
  m = mso_of(after);
  CHECK(m.streams == 4 && m.overlap == 2);
  // Truncated and bit-flipped: never past the data, and the result stays in range.
  const std::vector<uint8_t> e = mso_edid(0x24);
  for (size_t n = 0; n <= e.size(); ++n) {
    m = mso_of(std::vector<uint8_t>(e.begin(), e.begin() + long(n)));
    CHECK(n == e.size() ? m.streams == 2 : m.streams == 0);   // the DisplayID block is the last one
  }
  for (size_t byte = 0; byte < e.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = e;
      f[byte] ^= uint8_t(1u << bit);
      m = mso_of(f);
      CHECK((m.streams == 0 || m.streams == 2 || m.streams == 4) && m.overlap <= 8 && (m.streams != 0 || m.overlap == 0));
    }
  }

  // A 2 x 964-pixel segment with 4 pixels overlap is a 1920-pixel picture at twice the clock; and back.
  ModeTiming seg;
  seg.clock_khz = 74250;
  seg.hdisplay = seg.hblank_start = 964, seg.hsync_start = 1008, seg.hsync_end = 1030, seg.htotal = seg.hblank_end = 1104;
  seg.vdisplay = seg.vblank_start = 1080, seg.vsync_start = 1084, seg.vsync_end = 1089, seg.vtotal = seg.vblank_end = 1125;
  ModeTiming full;
  CHECK(skl_mso_full_timing(seg, 2, 4, &full));
  CHECK(full.clock_khz == 148500 && full.hdisplay == 1920 && full.hblank_start == 1920 && full.hsync_start == 2008 && full.hsync_end == 2052);
  CHECK(full.htotal == 2200 && full.hblank_end == 2200 && full.vdisplay == 1080 && full.vtotal == 1125 && full.vsync_start == 1084);
  ModeTiming back;
  CHECK(skl_mso_segment_timing(full, 2, 4, &back) && back == seg);
  CHECK(skl_mso_full_timing(seg, 4, 0, &full) && full.hdisplay == 3856 && full.htotal == 4416 && full.clock_khz == 297000);
  CHECK(skl_mso_segment_timing(full, 4, 0, &back) && back == seg);
  // Not a split, a field below the overlap, a clock that overflows, a field that does not divide.
  CHECK(!skl_mso_full_timing(seg, 1, 0, &full) && !skl_mso_segment_timing(seg, 0, 0, &back));
  ModeTiming tiny = seg;
  tiny.hdisplay = 3;
  CHECK(!skl_mso_full_timing(tiny, 2, 4, &full));
  ModeTiming fast = seg;
  fast.clock_khz = 0xF0000000u;
  CHECK(!skl_mso_full_timing(fast, 2, 0, &full));
  ModeTiming odd = full;
  odd.hsync_start = 2009;
  CHECK(!skl_mso_segment_timing(odd, 2, 0, &back));
}

ModeTiming mode_of(const std::vector<uint8_t>& e, uint32_t index) {
  SklEdidTiming t[4];
  uint32_t preferred = 0;
  (void)skl_edid_timings(ConstByteView(e.data(), e.size()), ArrayView<SklEdidTiming>(t, 4), &preferred);
  return t[index].mode;
}

void test_plans() {
  const std::vector<uint8_t> e = drivertest::monitor_edid(true);
  const ModeTiming m1080 = mode_of(e, 0), m720 = mode_of(e, 1);
  SklConnector hdmi;
  hdmi.port = kPortB, hdmi.kind = SklOutputKind::Hdmi;
  SklHdmiSink sink;
  sink.hdmi = true;
  SklOutputPlan plan;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, m1080, true, true, nullptr, sink, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 148500 && plan.transcoder == 0 && plan.hdmi_infoframes && !plan.hdmi_scrambling && plan.bpc == 8);
  CHECK(plan.modeset.mode.hdisplay == 1920 && !plan.modeset.dp);
  // DVI: no infoframes; 165 MHz single link.
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Dvi, m1080, true, true, nullptr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(!plan.hdmi_infoframes);
  ModeTiming fast = m1080;
  fast.clock_khz = 200000;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Dvi, fast, true, true, nullptr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  // HDMI 2.0 rates: refused without SCDC, scrambled with it.
  ModeTiming uhd = m1080;
  uhd.clock_khz = 594000;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, uhd, true, true, nullptr, sink, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  SklHdmiSink hf = sink;
  hf.scdc = true, hf.max_tmds_khz = 600000;
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, uhd, true, true, nullptr, hf, kPipeA, &plan) == OutputStatus::Ok && plan.hdmi_scrambling);
  // Skylake tops out at 300 MHz.
  CHECK(skl_output_plan(skl(), hdmi, SklOutputKind::Hdmi, uhd, true, true, nullptr, hf, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  // An empty mode.
  CHECK(skl_output_plan(icl(), hdmi, SklOutputKind::Hdmi, ModeTiming{}, true, true, nullptr, sink, kPipeA, &plan) == OutputStatus::BadMode);
  // DP: the lowest link that carries the mode. 720p at 24 bpp is 1.78 Gb/s: RBR (1.62) x 2 lanes.
  SklConnector dp;
  dp.port = kPortB, dp.kind = SklOutputKind::Dp, dp.dp_max_lanes = 4;
  DpSinkCaps caps;
  caps.rev = 0x12, caps.max_link_rate_code = 0x14, caps.max_lanes = 4;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m720, true, true, &caps, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 162000 && plan.lanes == 2 && plan.modeset.dp && plan.modeset.m_n.link_n != 0);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m1080, true, true, &caps, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.port_clock == 162000 && plan.lanes == 4);
  // A one-lane RBR sink cannot carry 1080p; no sink at all.
  caps.max_lanes = 1, caps.max_link_rate_code = 0x06;
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m1080, true, true, &caps, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::LinkTooSlow);
  CHECK(skl_output_plan(icl(), dp, SklOutputKind::Dp, m1080, true, true, nullptr, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::NoSink);
  // eDP on port A below version 12 uses transcoder EDP, and the sink's rate table.
  SklConnector edp;
  edp.port = kPortA, edp.kind = SklOutputKind::Edp, edp.dp_max_lanes = 4;
  DpSinkCaps panel;
  panel.rev = 0x14, panel.max_lanes = 4, panel.max_link_rate_code = 0x0A;
  panel.edp_rates[0] = 216000, panel.edp_rates[1] = 270000, panel.edp_rate_count = 2;
  CHECK(skl_output_plan(icl(), edp, SklOutputKind::Edp, m1080, true, true, &panel, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.transcoder == kTranscoderEdp && plan.port_clock == 216000 && plan.lanes == 4);
  CHECK(skl_output_plan(tgl(), edp, SklOutputKind::Edp, m1080, true, true, &panel, SklHdmiSink{}, kPipeA, &plan) == OutputStatus::Ok);
  CHECK(plan.transcoder == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_connectors();
  test_default_pins();
  test_edid_timings();
  test_edid_hdmi();
  test_cta_vics();
  test_cta_video_blocks();
  test_displayid();
  test_displayid_edid();
  test_edid_mso();
  test_plans();
  if (g_failed == 0) printf("IntelDisplaySklConnectorsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
