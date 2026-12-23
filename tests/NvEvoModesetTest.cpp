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

// Full mode sets of the NvEvo unit (DisplayEvo.md 10.3, 12.3, 12.4, 12.7, 12.8, 12.9, 15) against FakeNvEvoDisplay with a model of the EVO2
// supervisor and core notifier, FakeNvEvoBios and FakeNvEvoDpSink:
// - the EDID's detailed timings (base block and CTA extension: sizes, refresh, polarities, preferred, duplicates, interlaced and stereo
//   left out) and the ELD, with truncation and every single-bit flip of the EDID;
// - the route of a VBIOS-lit head, the attach and detach methods (OR SET_CONTROL, raster, output resource, dither, procamp; PIOR clock
//   doubling);
// - the host's output engine on GF119 (HDMI on SOR 0 with power, HDMI and HDA; DP on SOR 1 trained over the fake sink with the SST values;
//   a DAC; the refusals) and on GM204 (the routing policy writes the pad's routing);
// - the display device with the engine: the refresh changed to another EDID timing (detach commit, supervisor stages 1, 2 and 3 run from
//   the polled interrupt work while the commit waits, attach commit, VPLL), a raster changed to the size asked for, a dark DP connector
//   lit on a free head with link training before the commit, a head turned off when a layout leaves it out, a failed training that leaves
//   the picture as it was, no free head; and on GV100 the first monitor lit from nothing through window 0.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvEvoDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoModeset.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSuperStage.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;
using hardware::ConnectorInfo;
using hardware::MonitorMode;
using hardware::ScanoutPlacement;
using nvevotest::FakeNvEvoBios;
using nvevotest::FakeNvEvoDpSink;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

// ---------------------------------------------------------------------------------------------------------------------------------------
// EDIDs written from the EDID 1.4 and CTA-861 layouts

struct Dtd {
  uint32_t khz, ha, hb, hso, hsw, va, vb, vso, vsw;
  uint8_t flags;
};
void put_dtd(uint8_t* d, const Dtd& t) {
  d[0] = static_cast<uint8_t>((t.khz / 10) & 0xff);
  d[1] = static_cast<uint8_t>((t.khz / 10) >> 8);
  d[2] = static_cast<uint8_t>(t.ha & 0xff);
  d[3] = static_cast<uint8_t>(t.hb & 0xff);
  d[4] = static_cast<uint8_t>((t.ha >> 8) << 4 | (t.hb >> 8));
  d[5] = static_cast<uint8_t>(t.va & 0xff);
  d[6] = static_cast<uint8_t>(t.vb & 0xff);
  d[7] = static_cast<uint8_t>((t.va >> 8) << 4 | (t.vb >> 8));
  d[8] = static_cast<uint8_t>(t.hso & 0xff);
  d[9] = static_cast<uint8_t>(t.hsw & 0xff);
  d[10] = static_cast<uint8_t>((t.vso & 0xf) << 4 | (t.vsw & 0xf));
  d[11] = static_cast<uint8_t>((t.hso >> 8 & 3) << 6 | (t.hsw >> 8 & 3) << 4 | (t.vso >> 4 & 3) << 2 | (t.vsw >> 4 & 3));
  for (int i = 12; i < 17; ++i) d[i] = 0;
  d[17] = t.flags;
}
void checksum(std::vector<uint8_t>& e, size_t block) {
  uint8_t sum = 0;
  for (size_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[block * 128 + i]);
  e[block * 128 + 127] = static_cast<uint8_t>(0x100 - sum);
}

constexpr Dtd k1080p60{148500, 1920, 280, 88, 44, 1080, 45, 4, 5, 0x1e};
constexpr Dtd k1080p50{148500, 1920, 720, 528, 44, 1080, 45, 4, 5, 0x1e};
constexpr Dtd k720p60{74250, 1280, 370, 110, 40, 720, 30, 5, 5, 0x1a};   // +H -V
constexpr Dtd k1080i{74250, 1920, 280, 88, 44, 540, 22, 2, 5, 0x9e};    // interlaced: left out
constexpr Dtd k1024stereo{65000, 1024, 320, 24, 136, 768, 38, 3, 6, 0x38};

// The base block: header, "DEL", EDID 1.3, digital, two DTDs (1080p60 first: preferred), a display name descriptor, `ext` extensions.
std::vector<uint8_t> base_block(const Dtd& first, const Dtd* second, uint8_t ext) {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xac, e[10] = 0x34, e[11] = 0x12;
  e[18] = 1, e[19] = 3, e[20] = 0x80;
  for (int i = 0x26; i < 0x36; ++i) e[i] = 0x01;
  put_dtd(&e[0x36], first);
  if (second) put_dtd(&e[0x48], *second);
  const uint8_t name[18] = {0, 0, 0, 0xfc, 0, 'T', 'E', 'S', 'T', ' ', 'T', 'V', 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20};
  for (int i = 0; i < 18; ++i) e[0x5a + i] = name[i];
  e[126] = ext;
  checksum(e, 0);
  return e;
}

// A TV: 1080p60 (preferred), 1080p50, and a CTA extension with 720p60, a 1080i and a repeated 1080p60, LPCM audio, speakers, HDMI.
std::vector<uint8_t> edid_tv() {
  std::vector<uint8_t> e = base_block(k1080p60, &k1080p50, 1);
  std::vector<uint8_t> x(128, 0);
  x[0] = 0x02, x[1] = 0x03, x[3] = 0x40;   // basic audio
  uint32_t o = 4;
  const uint8_t audio[4] = {0x23, 0x09, 0x07, 0x07};            // tag 1, 3 bytes: LPCM 2 channels
  const uint8_t speakers[4] = {0x83, 0x01, 0x00, 0x00};         // tag 4: FL/FR
  const uint8_t hdmi[6] = {0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}; // tag 3: the HDMI OUI, physical address 1.0.0.0
  for (uint8_t b : audio) x[o++] = b;
  for (uint8_t b : speakers) x[o++] = b;
  for (uint8_t b : hdmi) x[o++] = b;
  x[2] = static_cast<uint8_t>(o);
  put_dtd(&x[o], k720p60), o += 18;
  put_dtd(&x[o], k1080i), o += 18;
  put_dtd(&x[o], k1080p60), o += 18;
  e.insert(e.end(), x.begin(), x.end());
  checksum(e, 1);
  return e;
}
// A plain 1080p monitor (no extension).
std::vector<uint8_t> edid_1080p() { return base_block(k1080p60, &k1024stereo, 0); }

void edid_timings() {
  const std::vector<uint8_t> tv = edid_tv();
  NvEvoTiming t[kNvEvoMaxTimings];
  const uint32_t n = nv_evo_edid_timings(ConstByteView(tv.data(), tv.size()), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings));
  CHECK(n == 3);
  CHECK(t[0].preferred && t[0].mode.hdisplay == 1920 && t[0].mode.vdisplay == 1080 && t[0].refresh_millihz == 60000);
  CHECK(t[0].mode.clock_khz == 148500 && t[0].mode.hsync_start == 2008 && t[0].mode.hsync_end == 2052 && t[0].mode.htotal == 2200);
  CHECK(t[0].mode.vsync_start == 1084 && t[0].mode.vsync_end == 1089 && t[0].mode.vtotal == 1125);
  CHECK(!t[0].mode.hsync_negative && !t[0].mode.vsync_negative);
  CHECK(!t[1].preferred && t[1].mode.htotal == 2640 && t[1].refresh_millihz == 50000);
  CHECK(t[2].mode.hdisplay == 1280 && t[2].refresh_millihz == 60000 && !t[2].mode.hsync_negative && t[2].mode.vsync_negative);
  CHECK(nv_evo_same_timing(t[0].mode, t[0].mode) && !nv_evo_same_timing(t[0].mode, t[1].mode));
  CHECK(nv_evo_mode_refresh_millihz(NvEvoMode{}) == 0);
  // A smaller output array keeps the first ones.
  NvEvoTiming one[1];
  CHECK(nv_evo_edid_timings(ConstByteView(tv.data(), tv.size()), ArrayView<NvEvoTiming>(one, 1)) == 1 && one[0].preferred);
  // The stereo timing of the plain monitor is left out.
  const std::vector<uint8_t> plain = edid_1080p();
  CHECK(nv_evo_edid_timings(ConstByteView(plain.data(), plain.size()), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings)) == 1);
  // Truncation: under one block nothing; a partial extension is not read.
  CHECK(nv_evo_edid_timings(ConstByteView(tv.data(), 127), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings)) == 0);
  CHECK(nv_evo_edid_timings(ConstByteView(tv.data(), 200), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings)) == 2);
  std::vector<uint8_t> bad = tv;
  bad[3] = 0;
  CHECK(nv_evo_edid_timings(ConstByteView(bad.data(), bad.size()), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings)) == 0);
  // A DTD offset past the block: no DTDs read from it.
  bad = tv;
  bad[128 + 2] = 0xff;
  CHECK(nv_evo_edid_timings(ConstByteView(bad.data(), bad.size()), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings)) == 2);

  // The ELD (HDA ELD version 2): header, name, one SAD, HDMI, the speakers, manufacturer and product.
  uint8_t eld[kNvEvoEldMaxBytes];
  const uint32_t eld_bytes = nv_evo_eld_from_edid(ConstByteView(tv.data(), tv.size()), false, ByteView(eld, sizeof(eld)));
  CHECK(eld_bytes == 4u + eld[2] * 4u && eld_bytes >= 4 + 16 + 7 + 3);
  CHECK(eld[0] == 0x10 && (eld[4] & 0x1f) == 7 && (eld[4] >> 5) == 3 && (eld[5] >> 4) == 1 && (eld[5] & 0x0c) == 0 && eld[7] == 0x01);
  CHECK(eld[16] == 0x10 && eld[17] == 0xac && eld[18] == 0x34 && eld[19] == 0x12 && memcmp(&eld[20], "TEST TV", 7) == 0);
  CHECK(eld[27] == 0x09 && eld[28] == 0x07 && eld[29] == 0x07);
  CHECK(nv_evo_eld_from_edid(ConstByteView(tv.data(), tv.size()), true, ByteView(eld, sizeof(eld))) != 0 && (eld[5] & 0x0c) == 0x04);
  CHECK(nv_evo_eld_from_edid(ConstByteView(plain.data(), plain.size()), false, ByteView(eld, sizeof(eld))) == 0);
  CHECK(nv_evo_eld_from_edid(ConstByteView(tv.data(), tv.size()), false, ByteView(eld, 0x20)) == 0);
  CHECK(nv_evo_eld_from_edid(ConstByteView(tv.data(), 128), false, ByteView(eld, sizeof(eld))) == 0);
  // A data block running past the collection is not read.
  bad = tv;
  bad[128 + 4] = 0x3f;   // audio, 31 bytes
  CHECK(nv_evo_eld_from_edid(ConstByteView(bad.data(), bad.size()), false, ByteView(eld, sizeof(eld))) == 0);

  // Every single-bit flip and every truncation: no crash, no read outside, every timing one the head can take.
  for (size_t byte = 0; byte < tv.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = tv;
      f[byte] = static_cast<uint8_t>(f[byte] ^ (1u << bit));
      const uint32_t c = nv_evo_edid_timings(ConstByteView(f.data(), f.size()), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings));
      CHECK(c <= kNvEvoMaxTimings);
      for (uint32_t i = 0; i < c; ++i) {
        NvEvoRaster r;
        CHECK(nv_evo_raster(t[i].mode, r) == NvEvoStatus::Ok && !t[i].mode.interlaced);
      }
      const uint32_t e = nv_evo_eld_from_edid(ConstByteView(f.data(), f.size()), byte % 2 == 0, ByteView(eld, sizeof(eld)));
      CHECK(e <= kNvEvoEldMaxBytes);
    }
  }
  for (size_t len = 0; len <= tv.size(); ++len) {
    std::vector<uint8_t> f(tv.begin(), tv.begin() + static_cast<long>(len));
    CHECK(nv_evo_edid_timings(ConstByteView(f.data(), f.size()), ArrayView<NvEvoTiming>(t, kNvEvoMaxTimings)) <= 3);
    CHECK(nv_evo_eld_from_edid(ConstByteView(f.data(), f.size()), false, ByteView(eld, sizeof(eld))) <= kNvEvoEldMaxBytes);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Routes and methods

NvEvoMode mode_of(const Dtd& d) {
  NvEvoTiming t[4];
  std::vector<uint8_t> e = base_block(d, nullptr, 0);
  CHECK(nv_evo_edid_timings(ConstByteView(e.data(), e.size()), ArrayView<NvEvoTiming>(t, 4)) == 1);
  return t[0].mode;
}

bool list_has(const NvEvoMethodList& list, const NvEvoMethodList& ref) {
  for (uint32_t i = 0; i < ref.size(); ++i) {
    uint32_t got = 0, want = 0;
    if (!list.find(ref.offsets()[i], got) || !ref.find(ref.offsets()[i], want) || got != want) {
      printf("  method 0x%x missing or 0x%x\n", ref.offsets()[i], got);
      return false;
    }
  }
  return true;
}

void routes_and_methods() {
  const NvEvoChip gf = *nv_evo_identify_chipset(0xd9);
  const NvEvoMode m = mode_of(k1080p60);
  NvEvoOutputRoute r;
  r.valid = true, r.type = NvEvoOrType::Sor, r.index = 1, r.protocol = sor_protocol::kDpA, r.link = 1, r.depth = 6, r.bpc = 10;
  NvEvoMethodList list;
  CHECK(nv_evo_attach_methods(gf, 1, r, m, list) == NvEvoStatus::Ok);
  NvEvoMethodList ref;
  NvEvoOrControl oc;
  oc.type = NvEvoOrType::Sor, oc.index = 1, oc.head_mask = 2, oc.protocol = sor_protocol::kDpA, oc.pixel_depth = 6;
  CHECK(nv_evo_or_control(gf, oc, ref) == NvEvoStatus::Ok);
  NvEvoRaster raster;
  CHECK(nv_evo_raster(m, raster) == NvEvoStatus::Ok && nv_evo_head_mode(gf, 1, raster, ref) == NvEvoStatus::Ok);
  NvEvoHeadOutput ho;
  ho.depth = 6;
  CHECK(nv_evo_head_output_resource(gf, 1, ho, ref) == NvEvoStatus::Ok);
  CHECK(nv_evo_head_dither(gf, 1, nv_evo_dither_auto(24, 10), ref) == NvEvoStatus::Ok);
  CHECK(list_has(list, ref));
  // The detach: the core surface off and the OR without a head.
  list.clear(), ref.clear();
  CHECK(nv_evo_detach_methods(gf, 1, r, list) == NvEvoStatus::Ok);
  oc.head_mask = 0, oc.pixel_depth = 0;
  CHECK(nv_evo_or_control(gf, oc, ref) == NvEvoStatus::Ok && list_has(list, ref));
  NvEvoCoreSurface off;
  ref.clear();
  CHECK(nv_evo_head_core_surface(gf, 1, off, ref) == NvEvoStatus::Ok && list_has(list, ref));
  // A PIOR on G84: the head runs at twice the clock.
  const NvEvoChip g84 = *nv_evo_identify_chipset(0x84);
  NvEvoOutputRoute p;
  p.valid = true, p.type = NvEvoOrType::Pior, p.index = 0, p.double_clock = true;
  list.clear(), ref.clear();
  CHECK(nv_evo_attach_methods(g84, 0, p, m, list) == NvEvoStatus::Ok);
  NvEvoRaster doubled = raster;
  doubled.clock_khz *= 2, doubled.clock_hz = 0;
  CHECK(nv_evo_head_mode(g84, 0, doubled, ref) == NvEvoStatus::Ok && list_has(list, ref));
  // Refusals.
  NvEvoOutputRoute invalid;
  CHECK(nv_evo_attach_methods(gf, 0, invalid, m, list) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_attach_methods(gf, 8, r, m, list) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_detach_methods(gf, 0, invalid, list) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_attach_methods(gf, 0, r, NvEvoMode{}, list) != NvEvoStatus::Ok);

  // The route of a VBIOS-lit head: the OR, its protocol and link, the depth back in EVO codes.
  NvEvoBootHead b;
  b.output.found = true, b.output.has_output = true, b.output.type = NvEvoOrType::Sor, b.output.index = 2;
  b.output.state.protocol = sor_protocol::kTmdsB, b.output.state.link_mask = 2, b.state.depth = 5;
  b.output.output.type = dcb_type::kTmds;
  CHECK(nv_evo_route_from_boot(gf, b, r) == NvEvoStatus::Ok && r.valid && r.index == 2 && r.link == 2 && r.depth == 5 && r.bpc == 8 && !r.panel);
  const NvEvoChip gv = *nv_evo_identify_chipset(0x140);
  b.state.depth = 5, b.output.output.edp = true, b.output.output.type = dcb_type::kDp;
  CHECK(nv_evo_route_from_boot(gv, b, r) == NvEvoStatus::Ok && r.depth == 6 && r.bpc == 10 && r.panel);
  b.output.found = false;
  CHECK(nv_evo_route_from_boot(gf, b, r) == NvEvoStatus::BadArgument && !r.valid);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The host's engine

NvEvoDcbOutput dcb(uint8_t type, uint8_t or_mask, uint8_t connector, uint8_t i2c, bool hdmi = false) {
  NvEvoDcbOutput o;
  o.type = type;
  o.or_mask = or_mask;
  o.link = type == dcb_type::kCrt ? 0 : 1;
  o.heads = 0xf;
  o.connector = connector;
  o.i2c_index = i2c;
  o.hdmi_allowed = hdmi;
  return o;
}

// The links of the tests: DP outputs reach `sink`, nothing has a DDC bus.
struct Links final : INvEvoLinkProvider {
  explicit Links(FakeNvEvoDpSink& s) : sink(s) {}
  hardware::IDpcdAux* dpcd(uint32_t, const NvEvoDcbOutput& o) override { return o.type == dcb_type::kDp && dp ? &sink : nullptr; }
  hardware::II2cBus* ddc(uint32_t, const NvEvoDcbOutput&) override { return nullptr; }
  FakeNvEvoDpSink& sink;
  bool dp = true;
};

NvEvoResources resources(uint32_t heads, bool nvd) {
  NvEvoResources r;
  r.head_mask = heads;
  r.sor_mask = 0xf;
  r.dac_mask = nvd ? 0 : 0x7;
  return r;
}

// Everything an engine needs for one chip, with self-clearing power triggers.
struct EngineRig {
  explicit EngineRig(uint32_t chipset, uint32_t heads = 0xf)
      : c(*nv_evo_identify_chipset(chipset)), fake(c), res(resources(heads, c.family == NvEvoFamily::NvDisplay)), outputs(fake.bar, fake.time, c),
        stage(fake.bar, c, res, outputs, bios), links(sink) {
    for (uint32_t i = 0; i < 8; ++i) {
      fake.bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);   // SOR power apply
      fake.bar.define(0x61c034 + i * 0x800).self_clearing(0x80000000u);   // DP lane power trigger
    }
    for (uint32_t i = 0; i < 4; ++i) fake.bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);   // DAC power apply
    sink.caps(0x12, dp_bw::kHbr2, 0x84);
    NvEvoOutputEngineParts p;
    p.bar0 = &fake.bar, p.time = &fake.time, p.resources = res, p.bios = &bios, p.outputs = &outputs, p.stage = &stage, p.links = &links;
    parts = p;
  }
  NvEvoOutputConfig config(uint32_t head, uint32_t dcb_index, const NvEvoDcbOutput& o, const NvEvoMode& m) {
    NvEvoOutputConfig cfg;
    cfg.head = head, cfg.dcb_index = dcb_index, cfg.output = o, cfg.mode = m;
    return cfg;
  }
  NvEvoChip c;
  FakeNvEvoDisplay fake;
  FakeNvEvoBios bios;
  NvEvoResources res;
  NvEvoOutputs outputs;
  NvEvoSuperStage stage;
  FakeNvEvoDpSink sink;
  Links links;
  NvEvoOutputEngineParts parts;
};

bool last_write(drivertest::RegisterModel& bar, uint32_t reg, uint32_t mask, uint32_t value) {
  const std::vector<uint64_t> w = bar.writes_to(reg);
  return !w.empty() && (w.back() & mask) == value;
}

void host_engine_gf119() {
  EngineRig rig(0xd9);
  NvEvoOutputEngine engine(rig.c, rig.parts);
  CHECK(engine.head_mask() == 0xf);
  const NvEvoMode m = mode_of(k1080p60);
  const std::vector<uint8_t> tv = edid_tv();
  uint8_t eld[kNvEvoEldMaxBytes];
  const uint32_t eld_bytes = nv_evo_eld_from_edid(ConstByteView(tv.data(), tv.size()), false, ByteView(eld, sizeof(eld)));

  // HDMI on SOR 0: powered, TMDS A, HDMI on, then audio plugged with the ELD.
  NvEvoOutputConfig cfg = rig.config(0, 0, dcb(dcb_type::kTmds, 1, 0, 0, true), m);
  cfg.hdmi_sink = true, cfg.audio = true, cfg.eld = ConstByteView(eld, eld_bytes);
  NvEvoOutputRoute r;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Ok);
  CHECK(r.valid && r.type == NvEvoOrType::Sor && r.index == 0 && r.protocol == sor_protocol::kTmdsA && r.link == 1 && r.hdmi && !r.audio);
  CHECK(last_write(rig.fake.bar, 0x61c004, 0x80000001u, 0x80000001u));
  CHECK(engine.finish(cfg, r) == NvEvoStatus::Ok && r.audio);
  CHECK(rig.fake.bar.peek(0x10ec10) == 0x80000003u);   // SOR 0 head 0: present and ELD valid
  // Released: audio unplugged, HDMI off, the SOR powered down.
  CHECK(engine.release(cfg, r) == NvEvoStatus::Ok && !r.valid && !r.audio && !r.hdmi);
  CHECK((rig.fake.bar.peek(0x10ec10) & 3u) == 0 && last_write(rig.fake.bar, 0x61c004, 0x80000001u, 0x80000000u));
  CHECK(engine.release(cfg, r) == NvEvoStatus::BadArgument);
  // The SOR is another head's: NoSpace, nothing left.
  cfg.sors_in_use = 1;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::NoSpace && !r.valid);
  cfg.sors_in_use = 0;

  // DP on SOR 1: trained at the fastest configuration that carries the mode, the SST values written, the link given to the supervisor.
  NvEvoOutputConfig dp = rig.config(1, 2, dcb(dcb_type::kDp, 2, 2, 2), m);
  CHECK(engine.prepare(dp, r) == NvEvoStatus::Ok);
  CHECK(r.index == 1 && r.protocol == sor_protocol::kDpA && r.dp.lanes == 4 && r.dp.bw == dp_bw::kHbr2 && r.dp.enhanced_framing && r.bpc == 8);
  CHECK(r.depth == 5 && rig.sink.writes_to(0x100).back().at(0) == dp_bw::kHbr2);
  CHECK(rig.bios.called("dp script0 out2 or1 link1"));
  CHECK(engine.finish(dp, r) == NvEvoStatus::Ok && !r.audio);
  CHECK(engine.release(dp, r) == NvEvoStatus::Ok && rig.bios.called("dp script4 out2 or1 link1"));
  // Training that never works: TrainingFailed and the SOR powered down again.
  rig.sink.hop(0).cr_never = true;
  CHECK(engine.prepare(dp, r) == NvEvoStatus::TrainingFailed && !r.valid && last_write(rig.fake.bar, 0x61c804, 0x80000001u, 0x80000000u));
  rig.sink.hop(0).cr_never = false;
  // No AUX channel: NotFound.
  rig.links.dp = false;
  CHECK(engine.prepare(dp, r) == NvEvoStatus::NotFound && !r.valid);
  rig.links.dp = true;

  // A DAC for the VGA connector.
  NvEvoOutputConfig vga = rig.config(2, 1, dcb(dcb_type::kCrt, 2, 1, 1), mode_of(k720p60));
  CHECK(engine.prepare(vga, r) == NvEvoStatus::Ok && r.type == NvEvoOrType::Dac && r.index == 1);
  CHECK(engine.release(vga, r) == NvEvoStatus::Ok);
  // Refusals: TV, a head the output may not use, external DP, a head past the mask.
  CHECK(engine.prepare(rig.config(0, 3, dcb(dcb_type::kTv, 1, 3, 0xf), m), r) == NvEvoStatus::BadArgument);
  NvEvoDcbOutput only1 = dcb(dcb_type::kTmds, 1, 0, 0);
  only1.heads = 0x2;
  CHECK(engine.prepare(rig.config(0, 0, only1, m), r) == NvEvoStatus::BadArgument);
  NvEvoDcbOutput external = dcb(dcb_type::kDp, 1, 4, 0);
  external.location = 1;
  CHECK(engine.prepare(rig.config(0, 4, external, m), r) == NvEvoStatus::Unsupported);
  CHECK(engine.prepare(rig.config(4, 0, dcb(dcb_type::kTmds, 1, 0, 0), m), r) == NvEvoStatus::BadArgument);
  // An engine missing a part.
  NvEvoOutputEngineParts missing = rig.parts;
  missing.links = nullptr;
  NvEvoOutputEngine broken(rig.c, missing);
  CHECK(broken.prepare(cfg, r) == NvEvoStatus::BadArgument);
  // GSP-RM: the host engine does not touch the display.
  const NvEvoChip ad = *nv_evo_identify_chipset(0x192);
  NvEvoOutputEngine gsp(ad, rig.parts);
  CHECK(gsp.prepare(cfg, r) == NvEvoStatus::GspOwned);
}

void host_engine_gm204() {
  EngineRig rig(0x124);
  NvEvoOutputEngine engine(rig.c, rig.parts);
  const NvEvoMode m = mode_of(k1080p60);
  // Pad 0 is not routed: the routing policy picks a free SOR and writes the pad's routing (FRONTEND = SOR + 1).
  NvEvoOutputConfig cfg = rig.config(0, 0, dcb(dcb_type::kTmds, 1, 0, 0), m);
  cfg.sors_in_use = 0x1;
  NvEvoOutputRoute r;
  CHECK(engine.prepare(cfg, r) == NvEvoStatus::Ok && r.routed && r.index != 0);
  CHECK((rig.fake.bar.peek(0x612308) & 0xfu) == r.index + 1);
  // Released: the routing is taken away again.
  CHECK(engine.release(cfg, r) == NvEvoStatus::Ok && (rig.fake.bar.peek(0x612308) & 0xfu) == 0);
  // eDP keeps the pad's own SOR, and NoSpace when another head has it.
  NvEvoDcbOutput edp = dcb(dcb_type::kDp, 2, 1, 1);
  edp.edp = true;
  NvEvoOutputConfig e = rig.config(1, 1, edp, m);
  e.sors_in_use = 0x2;
  CHECK(engine.prepare(e, r) == NvEvoStatus::NoSpace && !r.valid);
  e.sors_in_use = 0;
  CHECK(engine.prepare(e, r) == NvEvoStatus::Ok && r.index == 1 && r.panel && r.dp.lanes == 4);
  CHECK(engine.release(e, r) == NvEvoStatus::Ok);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The display device with an engine

struct Channel {
  Channel(const NvEvoChip& c, FakeNvEvoDisplay& fake, NvEvoChannelKind kind, uint32_t index) : ring(1024, 0xcccccccc) {
    NvEvoChannelId id;
    ok = nv_evo_channel(c, kind, index, id) == NvEvoStatus::Ok;
    user = nv_evo_user_area(c, id);
    push.emplace_back(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::SysCoherent);
    fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  }
  bool ok = false;
  std::vector<uint32_t> ring;
  NvEvoUserArea user;
  std::vector<NvEvoPushBuffer> push;
};

struct FakeEdid final : INvEvoEdidSource {
  std::vector<std::vector<uint8_t>> by_dcb = std::vector<std::vector<uint8_t>>(8);
  uint32_t read_edid(uint32_t dcb_index, const NvEvoDcbOutput&, ByteView out) override {
    if (dcb_index >= by_dcb.size()) return 0;
    const std::vector<uint8_t>& d = by_dcb[dcb_index];
    const size_t n = d.size() < out.size() ? d.size() : out.size();
    out.first(n).copy_from(ConstByteView(d.data(), n));
    return static_cast<uint32_t>(n);
  }
};

constexpr uint32_t kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u, kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u;

// A GF119 with head 0 lit by the VBIOS on SOR 0 (HDMI, 1080p60), connectors HDMI (a TV), VGA (nothing) and DP (a 1080p monitor), and a
// model of the EVO2 supervisor (12.3): every core method is copied to the assembly state (0x660000 + method); an UPDATE whose OR or head
// state differs from the armed state (0x640000 + method) flags those heads (0x6101d4 + h * 0x800: bit 12, bit 16 for a new clock) and
// raises stage 1 (0x6100ac bit 0, 0x610088 bit 20); each release (0x6101d0 = 0x80000000) raises the next stage, the armed state takes the
// assembly state before stage 3, and after stage 3 the core notifier is written. An UPDATE that changes nothing armed answers the
// notifier 300 us later.
struct DeviceRig : EngineRig {
  explicit DeviceRig(uint32_t heads = 0xf, bool light = true)
      : EngineRig(0xd9, heads), core(c, fake, NvEvoChannelKind::Core, 0), sync(0x400, 0), vram(16u << 20, 0x5a), super(stage, nullptr),
        irq(fake.bar, c, NvEvoInterruptContext{heads, false}, nullptr, nullptr, super) {
    bios.dcb_ = {dcb(dcb_type::kTmds, 1, 0, 0, true), dcb(dcb_type::kCrt, 1, 1, 1), dcb(dcb_type::kDp, 2, 2, 2)};
    if (light) {
      poke_both(0x200, 0x0101u);
      poke_both(0x404, 5u << 6);
      poke_both(0x414, kTotal);
      poke_both(0x418, kSyncEnd);
      poke_both(0x41c, kBlankEnd);
      poke_both(0x420, kBlankStart);
      poke_both(0x450, 148500000);
    }
    boot_ok = nv_evo_read_boot_state(fake.bar, c, stage, res.head_mask, false, boot) == NvEvoStatus::Ok;
    edid.by_dcb[0] = edid_tv();
    edid.by_dcb[2] = edid_1080p();
    memory.cpu = ByteView(vram.data(), vram.size());
    memory.image = NvEvoSurfaceRef{0xfb000000u, 0x100000, surface_target::kVram};
    parts.irq = &irq;
    (void)irq.start("nvevo-test");   // no thread under KernelStubs: polled from the engine's service()
    fake.bar.define(0x610088).on_read([this](uint64_t) -> uint64_t { return (fake.bar.peek(0x6100ac) & 7u) ? 1u << 20 : 0u; });
    fake.bar.define(0x6101d0).on_write([this](uint64_t v) {
      if (v != 0x80000000u || stage_now == 0) return;
      ++releases;
      for (uint32_t h = 0; h < 4; ++h) fake.bar.poke(0x6101d4 + h * 0x800, head_flags[h]);   // the next stage sees the same heads
      if (stage_now == 1) {
        stage_now = 2;
        fake.bar.poke(0x6100ac, fake.bar.peek(0x6100ac) | 2u);
      } else if (stage_now == 2) {
        for (const auto& kv : assembly) fake.bar.poke(0x640000 + kv.first, kv.second);
        stage_now = 3;
        fake.bar.poke(0x6100ac, fake.bar.peek(0x6100ac) | 4u);
      } else {
        stage_now = 0;
        for (uint32_t h = 0; h < 4; ++h) fake.bar.poke(0x6101d4 + h * 0x800, 0), head_flags[h] = 0;
        ++supervisor_runs;
        if (notify_pending) fake.time.at(100, [this] { sync[0] = 1; });
      }
    });
    fake.on_method = [this](uint32_t user, uint32_t method, uint32_t data) {
      if (user != core.user.offset) return;
      if (method == 0x84) notify = (data >> 31) != 0;
      if (method != 0x80) {
        assembly[method] = data;
        fake.bar.poke(0x660000 + method, data);
        return;
      }
      ++updates;
      // Which heads the UPDATE changes: an OR whose owner, protocol or depth changes, a raster or clock that changes.
      uint32_t heads_changed = 0, clock_changed = 0;
      for (const auto& kv : assembly) {
        const uint32_t m = kv.first;
        const uint32_t armed = fake.bar.peek(0x640000 + m);
        if (armed == kv.second) continue;
        if (m >= 0x180 && m < 0x380 && (m & 0x1f) == 0) heads_changed |= (armed | kv.second) & 0xfu;
        if (m >= 0x400 && m < 0x400 + 4 * 0x300) {
          const uint32_t h = (m - 0x400) / 0x300, off = (m - 0x400) % 0x300;
          if (off == 0x414 - 0x400 || off == 0x450 - 0x400) heads_changed |= 1u << h;
          if (off == 0x450 - 0x400) clock_changed |= 1u << h;
        }
      }
      if (heads_changed == 0) {
        for (const auto& kv : assembly) fake.bar.poke(0x640000 + kv.first, kv.second);
        if (notify) fake.time.at(300, [this] { sync[0] = 1; });
        return;
      }
      for (uint32_t h = 0; h < 4; ++h) {
        head_flags[h] = (heads_changed >> h & 1u) ? (1u << 12 | ((clock_changed >> h & 1u) << 16)) : 0u;
        fake.bar.poke(0x6101d4 + h * 0x800, head_flags[h]);
      }
      stage_now = 1;
      notify_pending = notify;   // (NOTIFIER_CONTROL is turned off again right after the UPDATE)
      fake.bar.poke(0x6100ac, fake.bar.peek(0x6100ac) | 1u);
    };
  }
  void poke_both(uint32_t m, uint32_t v) {
    fake.bar.poke(0x640000 + m, v);
    fake.bar.poke(0x660000 + m, v);
    assembly[m] = v;
  }
  uint32_t core_value(uint32_t method) { return fake.method_value(core.user.offset, method); }
  ArrayView<uint32_t> sync_view() { return ArrayView<uint32_t>(sync.data(), sync.size()); }

  Channel core;
  std::vector<uint32_t> sync;
  std::vector<uint8_t> vram;
  NvEvoSuperSink super;
  NvEvoIrq irq;
  NvEvoBiosOutputList outputs_list{bios};
  FakeEdid edid;
  NvEvoScanoutMemory memory;
  NvEvoBootState boot;
  std::map<uint32_t, uint32_t> assembly;
  bool boot_ok = false, notify = false, notify_pending = false;
  uint32_t stage_now = 0, updates = 0, releases = 0, supervisor_runs = 0;
  uint32_t head_flags[4] = {};
};

uint32_t or_word(const NvEvoChip& c, uint32_t sor, uint32_t head_mask, uint8_t protocol, uint8_t depth, bool hneg = false, bool vneg = false) {
  NvEvoMethodList l;
  NvEvoOrControl oc;
  oc.type = NvEvoOrType::Sor, oc.index = sor, oc.head_mask = head_mask, oc.protocol = protocol, oc.pixel_depth = depth;
  oc.hsync_negative = hneg, oc.vsync_negative = vneg;
  uint32_t v = 0;
  CHECK(nv_evo_or_control(c, oc, l) == NvEvoStatus::Ok && l.find(nv_evo_or_control_offset(c, NvEvoOrType::Sor, sor), v));
  return v;
}

void device_modesets() {
  DeviceRig rig;
  CHECK(rig.boot_ok && rig.boot.count == 1);
  NvEvoOutputEngine engine(rig.c, rig.parts);
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs_list, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "GF119",
                         &engine);
  CHECK(dev.initialize() && dev.head_connector(0) == 0 && dev.width() == 1920);
  CHECK(rig.supervisor_runs == 0 && rig.updates == 1);   // the takeover changes nothing armed
  // The monitor's own timings are offered, with their refresh; the head's raster can be changed.
  MonitorMode mm[8];
  const uint32_t n = dev.device_modes(0, mm, 8);
  CHECK(n >= 3);
  bool has50 = false, has720 = false;
  for (uint32_t i = 0; i < n; ++i) {
    has50 |= mm[i].width == 1920 && mm[i].refresh_millihz == 50000;
    has720 |= mm[i].width == 1280 && mm[i].height == 720;
  }
  CHECK(has50 && has720 && dev.can_set_refresh(0) && !dev.can_set_refresh(1) && !dev.can_set_refresh(2));
  CHECK(dev.mode_available(0, 1280, 720) && dev.mode_available(2, 1920, 1080) && !dev.mode_available(0, 3840, 2160));
  ConnectorInfo info;
  CHECK(dev.connector_info(2, &info) && info.connected && info.preferred_width == 1920);   // dark, but its preferred timing is known

  // 50 Hz: detach and attach commits, the supervisor's three stages each time, the VPLL programmed for the head.
  CHECK(dev.set_refresh(0, 50000));
  CHECK(dev.last_error() == NvEvoDisplayError::None && rig.supervisor_runs == 2 && rig.releases == 6);
  NvEvoMode m;
  CHECK(dev.head_mode(0, m) && m.htotal == 2640 && nv_evo_mode_refresh_millihz(m) == 50000);
  CHECK(rig.core_value(0x414) == (1125u << 16 | 2640u) && rig.fake.bar.peek(0x640414) == (1125u << 16 | 2640u));
  CHECK(rig.fake.bar.peek(0x640200) == or_word(rig.c, 0, 1, sor_protocol::kTmdsA, 5));
  CHECK(!rig.bios.called("vpll head0 148500"));   // the same pixel clock: no VPLL
  CHECK(rig.bios.called("ied on2 out0 t0002 m0141 p1 f0 clk148500 or0 link1 head0"));
  CHECK(!dev.set_refresh(0, 75000) && dev.last_error() == NvEvoDisplayError::NoMode);
  CHECK(!dev.set_refresh(1, 60000));
  // HDMI audio followed the picture: SOR 0 head 0 has the ELD.
  CHECK(rig.fake.bar.peek(0x10ec10) == 0x80000003u);

  // 1280x720 is one of the TV's timings: shown at that raster (74.25 MHz), not scaled.
  const uint32_t runs = rig.supervisor_runs;
  CHECK(dev.set_display_mode(0, 1280, 720) && dev.width() == 1280 && rig.supervisor_runs == runs + 2);
  CHECK(dev.head_mode(0, m) && m.hdisplay == 1280 && m.clock_khz == 74250 && rig.core_value(0x450) == 74250000u);
  CHECK(rig.bios.called("vpll head0 74250"));
  // 800x600 is not: scaled on the current raster, no supervisor.
  CHECK(dev.set_display_mode(0, 800, 600) && rig.supervisor_runs == runs + 2 && dev.head_mode(0, m) && m.hdisplay == 1280);
  // 1024x768 does not fit the 720-line raster: the preferred timing that holds it (1080p60) is set and the picture scaled on it.
  CHECK(dev.set_display_mode(0, 1024, 768) && rig.supervisor_runs == runs + 4 && dev.head_mode(0, m) && m.hdisplay == 1920);

  // The DP monitor lit on a free head beside the TV: SOR 1, trained before the commit, the SST values, its own raster.
  const ScanoutPlacement two[2] = {{0, 0, 0, 1280, 720}, {2, 1280, 0, 1920, 1080}};
  CHECK(dev.apply_layout(two, 2, 3200, 1080));
  CHECK(dev.head_connector(0) == 0 && dev.head_connector(1) == 2 && dev.width() == 3200);
  NvEvoOutputRoute r;
  CHECK(dev.head_route(1, r) && r.type == NvEvoOrType::Sor && r.index == 1 && r.dp.lanes == 4 && r.dp.bw == dp_bw::kHbr2);
  CHECK(rig.fake.bar.peek(0x640220) == or_word(rig.c, 1, 2, sor_protocol::kDpA, 5));
  CHECK(rig.sink.writes_to(0x100).back().at(0) == dp_bw::kHbr2 && rig.bios.called("vpll head1 148500"));
  CHECK(dev.connector_info(2, &info) && info.preferred_width == 1920);

  // A layout without the TV: head 0 goes off (its OR has no owner, SOR 0 powered down, audio unplugged).
  const ScanoutPlacement dp_only{2, 0, 0, 1920, 1080};
  CHECK(dev.apply_layout(&dp_only, 1, 1920, 1080));
  CHECK(dev.head_connector(0) == ~0u && dev.head_connector(1) == 2 && !dev.head_mode(0, m));
  CHECK((rig.fake.bar.peek(0x640200) & 0xfu) == 0 && last_write(rig.fake.bar, 0x61c004, 0x80000001u, 0x80000000u));
  CHECK((rig.fake.bar.peek(0x10ec10) & 3u) == 0);
  CHECK(dev.primary_connector() == 2 && dev.mode_count() > 0);
  // And back to the TV alone, at its preferred timing on head 0, the DP link turned off (script 4).
  CHECK(dev.set_display_mode(0, 1920, 1080) && dev.head_connector(0) == 0 && dev.head_connector(1) == ~0u);
  CHECK(rig.bios.called("dp script4 out2 or1 link1") && dev.primary_connector() == 0);
}

void device_failures() {
  {
    // The DP sink never trains: lighting it fails, the TV keeps its picture.
    DeviceRig rig;
    NvEvoOutputEngine engine(rig.c, rig.parts);
    NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs_list, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n",
                           &engine);
    CHECK(dev.initialize());
    rig.sink.hop(0).cr_never = true;
    const ScanoutPlacement two[2] = {{0, 0, 0, 1920, 1080}, {2, 1920, 0, 1920, 1080}};
    CHECK(!dev.apply_layout(two, 2, 3840, 1080));
    CHECK(dev.last_error() == NvEvoDisplayError::OutputFailed && dev.last_status() == NvEvoStatus::TrainingFailed);
    CHECK(dev.head_connector(0) == 0 && dev.head_connector(1) == ~0u && dev.width() == 1920 && rig.supervisor_runs == 0);
    // A monitor larger than any timing.
    CHECK(!dev.set_display_mode(2, 2560, 1440) && dev.last_error() == NvEvoDisplayError::NoMode);
  }
  {
    // One head only: the second monitor has none.
    DeviceRig rig(0x1);
    NvEvoOutputEngine engine(rig.c, rig.parts);
    NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs_list, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n",
                           &engine);
    CHECK(dev.initialize() && !dev.supports_multiple_displays());
    const ScanoutPlacement two[2] = {{0, 0, 0, 1920, 1080}, {2, 1920, 0, 1920, 1080}};
    CHECK(!dev.apply_layout(two, 2, 3840, 1080) && dev.last_error() == NvEvoDisplayError::NoHead);
    // set_display_mode moves the only head to the DP monitor.
    CHECK(dev.set_display_mode(2, 1920, 1080) && dev.head_connector(0) == 2);
  }
  {
    // Nothing lit: the first connected monitor is lit at its preferred timing.
    DeviceRig rig(0xf, false);
    CHECK(rig.boot.count == 0);
    NvEvoOutputEngine engine(rig.c, rig.parts);
    NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs_list, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n",
                           &engine);
    CHECK(dev.initialize() && dev.head_connector(0) == 0 && dev.width() == 1920 && rig.supervisor_runs == 1);
    CHECK(rig.fake.bar.peek(0x640200) == or_word(rig.c, 0, 1, sor_protocol::kTmdsA, 5));
    // No monitor anywhere: NoLitHead.
    DeviceRig empty(0xf, false);
    empty.edid.by_dcb[0].clear();
    empty.edid.by_dcb[2].clear();
    NvEvoOutputEngine e2(empty.c, empty.parts);
    NvEvoDisplayDevice d2(empty.fake.time, empty.c, empty.outputs_list, empty.edid, empty.core.push[0], {}, empty.sync_view(), empty.memory,
                          empty.boot, "n", &e2);
    CHECK(!d2.initialize() && d2.last_error() == NvEvoDisplayError::NoLitHead);
  }
}

// GV100: nothing lit; the first monitor is lit through window 0 with the GM200+ routing.
void gv100_from_dark() {
  EngineRig rig(0x140);
  Channel core(rig.c, rig.fake, NvEvoChannelKind::Core, 0);
  std::vector<Channel> windows;
  windows.reserve(8);
  for (uint32_t w = 0; w < 8; ++w) windows.emplace_back(rig.c, rig.fake, NvEvoChannelKind::Window, w);
  NvEvoPushBuffer* wp[8];
  for (uint32_t w = 0; w < 8; ++w) wp[w] = &windows[w].push[0];
  std::vector<uint32_t> sync(0x400, 0);
  std::vector<uint8_t> vram(16u << 20, 0);
  bool notify = false;
  uint32_t updates = 0;
  rig.fake.on_method = [&](uint32_t user, uint32_t method, uint32_t data) {
    if (user != core.user.offset) return;
    if (method == 0x20c) notify = (data >> 12 & 1u) != 0;
    if (method == 0x200) {
      ++updates;
      if (notify) rig.fake.time.at(300, [&sync] { sync[0] = 2u << 30; });
    }
  };
  rig.bios.dcb_ = {dcb(dcb_type::kTmds, 1, 0, 0, true), dcb(dcb_type::kDp, 2, 1, 1)};
  NvEvoBiosOutputList list(rig.bios);
  FakeEdid edid;
  edid.by_dcb[1] = edid_1080p();
  NvEvoBootState boot;
  CHECK(nv_evo_read_boot_state(rig.fake.bar, rig.c, rig.stage, 0xf, false, boot) == NvEvoStatus::Ok && boot.count == 0);
  NvEvoScanoutMemory memory;
  memory.cpu = ByteView(vram.data(), vram.size());
  memory.image = NvEvoSurfaceRef{0xfb000000u, 0x100000, surface_target::kVram};
  NvEvoOutputEngine engine(rig.c, rig.parts);
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, list, edid, core.push[0], ArrayView<NvEvoPushBuffer* const>(wp, 8),
                         ArrayView<uint32_t>(sync.data(), sync.size()), memory, boot, "GV100", &engine);
  CHECK(dev.initialize() && dev.head_connector(0) == 1 && dev.primary_connector() == 1 && updates == 1);
  NvEvoOutputRoute r;
  CHECK(dev.head_route(0, r) && r.routed && r.dp.lanes == 4);
  CHECK((rig.fake.bar.peek(0x612308 + 2 * 0x80) & 0xfu) == r.index + 1);   // pad 1, sublink A
  CHECK(rig.fake.method_value(core.user.offset, nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, r.index)) ==
        or_word(rig.c, r.index, 1, sor_protocol::kDpA, 5));
  CHECK(!rig.fake.methods(windows[0].user.offset).empty());
}

}  // namespace

int main() {
  edid_timings();
  routes_and_methods();
  host_engine_gf119();
  host_engine_gm204();
  device_modesets();
  device_failures();
  gv100_from_dark();
  if (g_failed) {
    printf("NvEvoModesetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoModesetTest: all passed\n");
  return 0;
}
