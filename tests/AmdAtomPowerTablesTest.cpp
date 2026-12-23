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

// Host test of the data tables of docs/Hardware/AMD/AtomBios.md section 11 (GFX_Info / gfx_info) and 15.3-15.8: ASIC_InternalSS_Info of every
// format revision (rate units, the /100 and /1000 rules, the capability gate), the APU override, PPLL_SS_Info and the DP id rule, the
// EnableSpreadSpectrumOnPPLL decision and parameters of each display generation with the 12.11 amount and step; the voltage object walk of
// 3.1 and 4.1 with every decoder; the VRAM_Info 2.1 MC register table; ASIC_ProfilingInfo leakage bins and VDDC ranges; the pre-PPLib power
// modes with each rule of 15.4 and the PPLib tables (frev 5 and 6). Every table is also read truncated at each declared size and every
// single-bit flip of an image holding them all is read by every reader (no crash, no read outside the image under ASan).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomGfxInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A table body written by offsets counted from the start of the table (the 4-byte header included, as the document's layouts count).
struct Body {
  std::vector<uint8_t> bytes;
  explicit Body(uint32_t table_size) : bytes(table_size > 4 ? table_size - 4 : 0, 0) {}
  void grow(uint32_t end) { if (bytes.size() < end - 4) bytes.resize(end - 4, 0); }
  void u8(uint32_t offset, uint32_t v) { grow(offset + 1); bytes.at(offset - 4) = static_cast<uint8_t>(v); }
  void u16(uint32_t offset, uint32_t v) { u8(offset, v & 0xFF); u8(offset + 1, (v >> 8) & 0xFF); }
  void u32(uint32_t offset, uint32_t v) { u16(offset, v & 0xFFFF); u16(offset + 2, v >> 16); }
};

struct Table {
  uint8_t index;
  std::vector<uint8_t> body;
  uint8_t frev, crev;
};

struct Opened {
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
};

bool open_image(const std::vector<Table>& tables, bool atomfirmware, Opened& out) {
  ImageBuilder b;
  if (atomfirmware) b.bytes()[ImageBuilder::kRomHeader + 2] = 2;
  for (const Table& t : tables) (void)b.data(t.index, t.body, t.frev, t.crev);
  out.bytes = b.build();
  return out.image.open(ConstByteView(out.bytes.data(), out.bytes.size())) == AtomError::None;
}

uint32_t table_offset(const std::vector<uint8_t>& bytes, uint8_t index) {
  const uint32_t at = ImageBuilder::kMasterData + 4 + 2 * index;
  return bytes[at] | (bytes[at + 1] << 8);
}

// Rewrites the declared size of data table `index` (to read a table truncated at that size).
void set_declared_size(std::vector<uint8_t>& bytes, uint8_t index, uint16_t size) { put16(bytes, table_offset(bytes, index), size); }

// ---------------------------------------------------------------------------------------------------------------------------------------
// Section 11

void test_gfx_info() {
  // Legacy GFX_Info 2.1 and 2.3: the shader-array bytes.
  for (uint8_t crev : {1, 3}) {
    Body b(crev == 1 ? 12 : 24);
    b.u8(0x4, 2); b.u8(0x5, 7); b.u8(0x6, 4); b.u8(0x7, 8); b.u8(0x8, 10); b.u8(0x9, 2); b.u8(0xA, 4); b.u8(0xB, 16);
    Opened o;
    CHECK(open_image({{data::kGFX_Info, b.bytes, 2, crev}}, false, o));
    AtomGfxConfig c;
    CHECK(read_gfx_config(o.image, &c) == AtomError::None);
    CHECK(c.gfxip_major == 7 && c.gfxip_minor == 2 && c.max_shader_engines == 4 && c.max_tile_pipes == 8 && c.tile_pipes_present);
    CHECK(c.max_cu_per_sh == 10 && c.max_sh_per_se == 2 && c.max_backends_per_se == 4 && c.max_texture_channel_caches == 16);
    CHECK(!c.gc_parameters && c.timer_refclk == 0);
  }
  // gfx_info 2.4 and 2.7: the GC parameters, no tile pipes; 2.2: the timer; 3.0: the active counts.
  for (uint8_t crev : {2, 4, 7}) {
    Body b(crev == 2 ? 44 : crev == 4 ? 72 : 112);
    b.u8(0x6, 2); b.u8(0x7, 0x55); b.u8(0x8, 20); b.u32(0x28, 10000);
    if (crev >= 4) {
      b.u8(0x2C, 18); b.u8(0x2D, 3);
      b.u16(0x30, 1024); b.u16(0x32, 64); b.u16(0x34, 1024); b.u16(0x36, 32); b.u16(0x38, 20); b.u16(0x3A, 64);
      b.u8(0x3C, 32); b.u8(0x3D, 16); b.u8(0x3E, 1); b.u8(0x3F, 32);
    }
    Opened o;
    CHECK(open_image({{data::kgfx_info, b.bytes, 2, crev}}, true, o));
    AtomGfxConfig c;
    CHECK(read_gfx_config(o.image, &c) == AtomError::None);
    CHECK(c.max_shader_engines == 2 && c.max_cu_per_sh == 20 && c.timer_refclk == 10000);
    CHECK(c.tile_pipes_present == (crev == 2) && c.max_tile_pipes == (crev == 2 ? 0x55 : 0));
    CHECK(c.gc_parameters == (crev >= 4));
    if (crev >= 4) {
      CHECK(c.num_gprs == 1024 && c.gs_prim_buffer_depth == 64 && c.parameter_cache_depth == 1024 && c.wave_size == 32 && c.max_waves_per_simd == 20);
      CHECK(c.lds_size == 64 && c.max_gs_threads == 32 && c.gs_table_depth == 16 && c.double_offchip_lds_buffer == 1 && c.max_scratch_slots_per_cu == 32);
      CHECK(c.active_cu_per_sh == 18 && c.active_rb_per_se == 3);
    }
    // Every shorter declared size: absent fields make the table malformed, never a read past it.
    for (uint32_t size = 4; size < b.bytes.size() + 4; ++size) {
      Opened t;
      CHECK(open_image({{data::kgfx_info, b.bytes, 2, crev}}, true, t));
      set_declared_size(t.bytes, data::kgfx_info, static_cast<uint16_t>(size));
      CHECK(t.image.open(ConstByteView(t.bytes.data(), t.bytes.size())) == AtomError::None);
      const uint32_t needed = crev == 2 ? 0x2C : 0x40;
      CHECK((read_gfx_config(t.image, &c) == AtomError::None) == (size >= needed));
    }
  }
  {
    Body b(136);
    b.u8(0x6, 6); b.u8(0x7, 16); b.u32(0x28, 2500); b.u8(0x2C, 8); b.u8(0x2D, 4); b.u8(0x2E, 6);
    Opened o;
    CHECK(open_image({{data::kgfx_info, b.bytes, 3, 0}}, true, o));
    AtomGfxConfig c;
    CHECK(read_gfx_config(o.image, &c) == AtomError::None);
    CHECK(c.max_shader_engines == 6 && c.max_tile_pipes == 16 && c.timer_refclk == 2500 && c.active_wgp_per_se == 8 && c.active_rb_per_se == 4 &&
          c.active_se == 6);
  }
  // Revisions that do not belong to the image's format.
  AtomGfxConfig c;
  Opened o;
  CHECK(open_image({{data::kgfx_info, Body(72).bytes, 2, 4}}, false, o));
  CHECK(read_gfx_config(o.image, &c) == AtomError::BadRevision);
  CHECK(open_image({{data::kgfx_info, Body(12).bytes, 2, 1}}, true, o));
  CHECK(read_gfx_config(o.image, &c) == AtomError::BadRevision);
  CHECK(open_image({{data::kgfx_info, Body(100).bytes, 2, 5}}, true, o));
  CHECK(read_gfx_config(o.image, &c) == AtomError::BadRevision);
  CHECK(open_image({}, true, o));
  CHECK(read_gfx_config(o.image, &c) == AtomError::TableMissing);
}

// Section 13: multimedia_info 2.1.
void test_multimedia_info() {
  Body b(24);
  b.u8(0x4, 5); b.u8(0x5, 7); b.u8(0x6, 3); b.u8(0x7, 4);
  b.u16(0x8, 4096); b.u16(0xA, 2304); b.u16(0xC, 3840); b.u16(0xE, 2160); b.u32(0x10, 0x00123456); b.u32(0x14, 0x89ABCDEF);
  Opened o;
  CHECK(open_image({{data::kmultimedia_info, b.bytes, 2, 1}}, true, o));
  AtomMultimediaInfo m;
  CHECK(read_multimedia_info(o.image, &m) == AtomError::None);
  CHECK(m.uvd_ip_min == 5 && m.uvd_ip_max == 7 && m.vce_ip_min == 3 && m.vce_ip_max == 4);
  CHECK(m.uvd_enc_max_width == 4096 && m.uvd_enc_max_height == 2304 && m.vce_enc_max_width == 3840 && m.vce_enc_max_height == 2160);
  CHECK(m.uvd_enc_max_bandwidth == 0x00123456u && m.vce_enc_max_bandwidth == 0x89ABCDEFu);
  // Every shorter declared size is malformed and leaves the result zeroed.
  for (uint32_t size = 4; size < 24; ++size) {
    Opened t;
    CHECK(open_image({{data::kmultimedia_info, b.bytes, 2, 1}}, true, t));
    set_declared_size(t.bytes, data::kmultimedia_info, static_cast<uint16_t>(size));
    CHECK(t.image.open(ConstByteView(t.bytes.data(), t.bytes.size())) == AtomError::None);
    CHECK(read_multimedia_info(t.image, &m) == AtomError::TableMalformed && m.uvd_ip_max == 0 && m.vce_enc_max_bandwidth == 0);
  }
  // Legacy images (MultimediaCapabilityInfo in that slot), other revisions, no table.
  CHECK(open_image({{data::kmultimedia_info, b.bytes, 2, 1}}, false, o));
  CHECK(read_multimedia_info(o.image, &m) == AtomError::BadRevision);
  CHECK(open_image({{data::kmultimedia_info, b.bytes, 2, 2}}, true, o));
  CHECK(read_multimedia_info(o.image, &m) == AtomError::BadRevision);
  CHECK(open_image({{data::kmultimedia_info, b.bytes, 1, 1}}, true, o));
  CHECK(read_multimedia_info(o.image, &m) == AtomError::BadRevision);
  CHECK(open_image({}, true, o));
  CHECK(read_multimedia_info(o.image, &m) == AtomError::TableMissing);
  AmdAtomImage closed;
  CHECK(read_multimedia_info(closed, &m) == AtomError::NotOpen);
  // Every bit flip and every truncated prefix of the image: no crash, no read out of bounds.
  CHECK(open_image({{data::kmultimedia_info, b.bytes, 2, 1}}, true, o));
  for (uint64_t bit = 0; bit < o.bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = o.bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage image;
    if (image.open(ConstByteView(flipped.data(), flipped.size())) == AtomError::None) (void)read_multimedia_info(image, &m);
  }
  for (size_t length = 0; length < o.bytes.size(); ++length) {
    AmdAtomImage image;
    if (image.open(ConstByteView(o.bytes.data(), length)) == AtomError::None) (void)read_multimedia_info(image, &m);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.3

std::vector<uint8_t> ss_entries(std::initializer_list<std::vector<uint32_t>> entries) {
  std::vector<uint8_t> out;
  for (const std::vector<uint32_t>& e : entries) {   // target, percentage, rate, clock id, mode
    const size_t at = out.size();
    out.resize(at + 12, 0);
    put32(out, static_cast<uint32_t>(at), e[0]);
    put16(out, static_cast<uint32_t>(at + 4), e[1]);
    put16(out, static_cast<uint32_t>(at + 6), e[2]);
    out[at + 8] = static_cast<uint8_t>(e[3]);
    out[at + 9] = static_cast<uint8_t>(e[4]);
  }
  return out;
}

void test_internal_ss() {
  const std::vector<uint8_t> body = ss_entries({{10000, 50, 3000, 4, 0x1}, {20000, 60, 3100, 4, 0x0}, {50000, 25, 3000, 2, 0x10}, {40000, 30, 2500, 1, 0}});
  AtomSpreadSpectrum ss;
  bool found = false;
  // frev 1: kHz, no division.
  {
    Opened o;
    CHECK(open_image({{data::kASIC_InternalSS_Info, body, 1, 1}}, false, o));
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 5000, 0, &found, &ss) == AtomError::None && found);
    CHECK(ss.percentage == 50 && ss.rate == 3000 && ss.rate_in_khz && ss.centre_spread() && ss.id == 4 && ss.target_clock == 10000 &&
          ss.percentage_divider == 100);
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 10000, 0, &found, &ss) == AtomError::None && found && ss.percentage == 50);
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 15000, 0, &found, &ss) == AtomError::None && found && ss.percentage == 60);
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 25000, 0, &found, &ss) == AtomError::None && !found);
    CHECK(find_internal_ss(o.image, AtomSsClock::Hdmi, 1, 0, &found, &ss) == AtomError::None && !found);
    // Engine and memory only with the capability bit.
    CHECK(find_internal_ss(o.image, AtomSsClock::Engine, 100, 0, &found, &ss) == AtomError::None && !found);
    CHECK(find_internal_ss(o.image, AtomSsClock::Engine, 100, 0x10, &found, &ss) == AtomError::None && found && ss.rate == 3000);
    CHECK(find_internal_ss(o.image, AtomSsClock::Memory, 100, 0x10, &found, &ss) == AtomError::None && !found);
    CHECK(find_internal_ss(o.image, AtomSsClock::Memory, 100, 0x08, &found, &ss) == AtomError::None && found && ss.rate == 2500);
  }
  // frev 2: 10 Hz; engine/memory divided by 100 only with crev 2.
  for (uint8_t crev : {1, 2}) {
    Opened o;
    CHECK(open_image({{data::kASIC_InternalSS_Info, body, 2, crev}}, false, o));
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 5000, 0, &found, &ss) == AtomError::None && found && ss.rate == 3000 && !ss.rate_in_khz);
    CHECK(find_internal_ss(o.image, AtomSsClock::Engine, 100, 0x10, &found, &ss) == AtomError::None && found);
    CHECK(ss.rate == (crev == 2 ? 30u : 3000u) && ss.rate_in_khz == (crev == 2) && ss.percentage_divider == 100);
  }
  // frev 3: engine/memory divided; the mode's /1000 bit.
  {
    Opened o;
    CHECK(open_image({{data::kASIC_InternalSS_Info, body, 3, 1}}, false, o));
    CHECK(find_internal_ss(o.image, AtomSsClock::Engine, 100, 0x10, &found, &ss) == AtomError::None && found);
    CHECK(ss.rate == 30 && ss.rate_in_khz && ss.percentage_divider == 1000);
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 100, 0, &found, &ss) == AtomError::None && found && ss.percentage_divider == 100);
  }
  {
    Opened o;
    CHECK(open_image({{data::kASIC_InternalSS_Info, body, 4, 1}}, false, o));
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 100, 0, &found, &ss) == AtomError::BadRevision);
    CHECK(open_image({}, false, o));
    CHECK(find_internal_ss(o.image, AtomSsClock::Tmds, 100, 0, &found, &ss) == AtomError::TableMissing && !found);
  }
  // A partial entry at the end of the declared size is not an entry.
  {
    std::vector<uint8_t> partial = ss_entries({{10000, 50, 3000, 5, 0}});
    partial.resize(11);
    Opened o;
    CHECK(open_image({{data::kASIC_InternalSS_Info, partial, 2, 1}}, false, o));
    CHECK(find_internal_ss(o.image, AtomSsClock::Hdmi, 100, 0, &found, &ss) == AtomError::None && !found);
  }

  // The APU override: crev 6-9, non-zero values replace.
  for (uint8_t crev : {5, 6, 7, 8, 9}) {
    Body igp(512);
    igp.u16(0x11C, 77);    // DVI percentage
    igp.u16(0x11E, 0);     // DVI rate: keep
    igp.u16(0x118, 0);     // HDMI percentage: keep
    igp.u16(0x11A, 4400);  // HDMI rate
    igp.u16(0x114, 11);
    igp.u16(0x116, 12);
    Opened o;
    CHECK(open_image({{data::kIntegratedSystemInfo, igp.bytes, 1, crev}}, false, o));
    const bool applies = crev >= 6;
    AtomSpreadSpectrum tmds;
    tmds.id = 4; tmds.percentage = 50; tmds.rate = 30; tmds.rate_in_khz = true;
    CHECK(apply_integrated_ss_override(o.image, &tmds) == AtomError::None);
    CHECK(tmds.percentage == (applies ? 77 : 50) && tmds.rate == 30 && tmds.rate_in_khz);
    AtomSpreadSpectrum hdmi;
    hdmi.id = 5; hdmi.percentage = 40; hdmi.rate = 3000;
    CHECK(apply_integrated_ss_override(o.image, &hdmi) == AtomError::None);
    CHECK(hdmi.percentage == 40 && hdmi.rate == (applies ? 4400u : 3000u));
    AtomSpreadSpectrum lvds;
    lvds.id = 6;
    CHECK(apply_integrated_ss_override(o.image, &lvds) == AtomError::None);
    CHECK(lvds.percentage == (applies ? 11 : 0) && lvds.rate == (applies ? 12u : 0u));
    AtomSpreadSpectrum dp;
    dp.id = 7; dp.percentage = 9;
    CHECK(apply_integrated_ss_override(o.image, &dp) == AtomError::None && dp.percentage == 9);
  }
  {
    Opened o;
    CHECK(open_image({{data::kIntegratedSystemInfo, Body(0x100).bytes, 1, 7}}, false, o));
    AtomSpreadSpectrum tmds;
    tmds.id = 4;
    CHECK(apply_integrated_ss_override(o.image, &tmds) == AtomError::TableMalformed);
    CHECK(open_image({}, false, o));
    CHECK(apply_integrated_ss_override(o.image, &tmds) == AtomError::None);
  }
}

std::vector<uint8_t> ppll_entries(std::initializer_list<std::vector<uint8_t>> entries) {
  std::vector<uint8_t> out;
  for (const std::vector<uint8_t>& e : entries) out.insert(out.end(), e.begin(), e.end());
  return out;
}

void test_ppll_ss() {
  // percentage (u16), type, step, delay, id, ref div, range
  const std::vector<uint8_t> e_lvds = {0x2C, 0x01, 0x01, 2, 3, 0x03, 12, 1};
  const std::vector<uint8_t> e_f1 = {0x10, 0x00, 0x00, 1, 2, 0xF1, 0, 2};
  const std::vector<uint8_t> e_f2 = {0x20, 0x00, 0x02, 1, 2, 0xF2, 7, 3};
  AtomSpreadSpectrum ss;
  bool found = false;
  Opened o;
  CHECK(open_image({{data::kPPLL_SS_Info, ppll_entries({e_f1, e_lvds, e_f2, e_lvds}), 1, 1}}, false, o));
  CHECK(find_ppll_ss(o.image, 3, &found, &ss) == AtomError::None && found);
  CHECK(ss.percentage == 0x12C && ss.type == 1 && ss.step == 2 && ss.delay == 3 && ss.id == 3 && ss.recommended_ref_div == 12 && ss.range == 1);
  CHECK(ss.centre_spread() && !ss.external() && ss.use_recommended_ref_div());
  CHECK(find_ppll_ss(o.image, 9, &found, &ss) == AtomError::None && !found);
  CHECK(find_ppll_ss_for_dp(o.image, false, &found, &ss) == AtomError::None && found && ss.id == 0xF2 && ss.external() && !ss.use_recommended_ref_div());
  CHECK(find_ppll_ss_for_dp(o.image, true, &found, &ss) == AtomError::None && found && ss.id == 0xF1);
  CHECK(open_image({{data::kPPLL_SS_Info, ppll_entries({e_lvds, e_f1}), 1, 1}}, false, o));
  CHECK(find_ppll_ss_for_dp(o.image, false, &found, &ss) == AtomError::None && found && ss.id == 0xF1);
  CHECK(open_image({{data::kPPLL_SS_Info, ppll_entries({e_lvds}), 1, 1}}, false, o));
  CHECK(find_ppll_ss_for_dp(o.image, false, &found, &ss) == AtomError::None && !found);
  CHECK(open_image({}, false, o));
  CHECK(find_ppll_ss(o.image, 3, &found, &ss) == AtomError::TableMissing);
}

void test_ss_programming() {
  AtomSpreadSpectrum on;
  on.percentage = 50;
  on.type = 0;
  on.rate = 3000;
  on.step = 6;     // (6 & 3) = 2
  on.delay = 13;   // (13 & 7) = 5
  on.range = 4;
  AtomSpreadSpectrum zero = on;
  zero.percentage = 0;
  AtomSpreadSpectrum external = on;
  external.type = 0x02;
  using G = AtomSsGeneration;
  using A = AtomSsAction;
  // 15.3 step 5.
  for (G g : {G::PreAvivo, G::Avivo, G::Dce3, G::Dce4, G::Dce5}) {
    CHECK(ss_action(g, true, on, false) == A::CallTable);
    CHECK(ss_action(g, true, on, true) == A::CallTable);       // sharing only matters for disabling
    CHECK(ss_action(g, false, on, true) == A::Nothing);
  }
  CHECK(ss_action(G::PreAvivo, false, on, false) == A::Nothing && ss_action(G::PreAvivo, true, zero, false) == A::Nothing &&
        ss_action(G::PreAvivo, true, external, false) == A::Nothing);
  CHECK(ss_action(G::Avivo, false, on, false) == A::ClearAvivoRegister && ss_action(G::Avivo, true, zero, false) == A::ClearAvivoRegister &&
        ss_action(G::Avivo, true, external, false) == A::ClearAvivoRegister);
  for (G g : {G::Dce3, G::Dce4, G::Dce5}) {
    CHECK(ss_action(g, false, on, false) == A::CallTable);
    CHECK(ss_action(g, true, zero, false) == A::Nothing && ss_action(g, true, external, false) == A::Nothing);
  }

  AtomSsPll pll;
  pll.pll = 1;
  pll.fb_div = 100;
  pll.frac_fb_div = 5;
  pll.ref_div = 2;
  pll.reference_clock = 2700;
  uint32_t ps[2];
  CHECK(build_ss_parameters(G::PreAvivo, true, on, pll, ps) == AtomError::None);
  CHECK(ps[0] == (50u | (0u << 16) | (uint32_t{(2 << 2) | (5 << 4)} << 24)) && ps[1] == 1);
  CHECK(build_ss_parameters(G::Avivo, true, on, pll, ps) == AtomError::None);
  CHECK(ps[0] == (50u | (6u << 24)) && ps[1] == (1u | (13u << 8) | (4u << 16)));
  CHECK(build_ss_parameters(G::Dce3, false, on, pll, ps) == AtomError::None);
  CHECK(ps[0] == (50u | (6u << 24)) && ps[1] == (0u | (13u << 8) | (4u << 16) | (1u << 24)));
  pll.pll = 2;
  CHECK(build_ss_parameters(G::Dce3, true, on, pll, ps) == AtomError::BadArgument);

  // 12.11 step 5: amount = (1005 x 50) / 10000 = 5 -> field 0x500; step = (2 x 5 x 2 x 3000 x 2048) / (125 x 25 x 27) = 1456 (down spread).
  AtomSsAmount amount;
  CHECK(ss_amount(on, pll, &amount) == AtomError::None && amount.amount == 5 && amount.amount_field == 0x500 && amount.step == 1456);
  AtomSpreadSpectrum centre = on;
  centre.type = 1;
  CHECK(ss_amount(centre, pll, &amount) == AtomError::None && amount.step == 2912);
  AtomSpreadSpectrum big = on;
  big.percentage = 1000;   // amount = 100 -> (10) | (90 << 8 masked to 0xA00)
  CHECK(ss_amount(big, pll, &amount) == AtomError::None && amount.amount == 100 && amount.amount_field == (10 | (0xA00 & (90 << 8))));
  AtomSsPll slow = pll;
  slow.reference_clock = 99;
  CHECK(ss_amount(on, slow, &amount) == AtomError::BadArgument);
  CHECK(build_ss_parameters(G::Dce4, true, on, slow, ps) == AtomError::BadArgument);

  pll.pll = 2;   // DCPLL
  CHECK(build_ss_parameters(G::Dce4, true, centre, pll, ps) == AtomError::None);
  CHECK(ps[0] == (50u | ((1u | 0x8u) << 16) | (1u << 24)) && ps[1] == (0x500u | (2912u << 16)));
  pll.pll = 1;
  CHECK(build_ss_parameters(G::Dce5, true, on, pll, ps) == AtomError::None);
  CHECK(ps[0] == ((0x4u << 16) | (1u << 24)) && ps[1] == (0x500u | (1456u << 16)));
  // Disabling needs no amount, so a zero reference clock does not matter.
  CHECK(build_ss_parameters(G::Dce5, false, on, slow, ps) == AtomError::None && ps[1] == 0 && ((ps[0] >> 24) & 0xFF) == 0);
  pll.pll = 3;
  CHECK(build_ss_parameters(G::Dce5, true, on, pll, ps) == AtomError::BadArgument);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.5, 15.6, 15.8

std::vector<uint8_t> object(uint8_t type, uint8_t mode, std::vector<uint8_t> payload) {
  std::vector<uint8_t> out = {type, mode, 0, 0};
  out.insert(out.end(), payload.begin(), payload.end());
  put16(out, 2, static_cast<uint32_t>(out.size()));
  return out;
}
std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const std::vector<uint8_t>& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
std::vector<uint8_t> le16(uint32_t v) { return {lo(v), hi(v)}; }
std::vector<uint8_t> le32(uint32_t v) { return {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }

std::vector<uint8_t> voltage_objects_v3() {
  return cat({
      object(1, kVoltageObjGpioLut, cat({{7, 2, 15, 0}, le32(0x30), le32(0x10), le16(900), le32(0x20), le16(1000)})),
      object(1, kVoltageObjSvid2, cat({le16(0x1234), {5, 6}, le32(0)})),
      object(4, kVoltageObjVrI2cInitSeq, cat({{9, 3, 0x70, 0x21, 1, 0, 0, 0}, le16(0x10), le16(850), le16(0x11), le16(860)})),
      object(1, kVoltageObjHighStateLeakageLut, cat({{3, 2, 0, 0}, le32(1200), le16(1100), le16(0xFF01), le16(5), le16(1150), le16(0xFF02), le16(6)})),
      object(1, kVoltageObjEvv, cat({le32(30000), le16(25), {1, 2}, std::vector<uint8_t>(56, 0)})),
  });
}

void test_voltage_objects() {
  Opened o;
  CHECK(open_image({{data::kVoltageObjectInfo, voltage_objects_v3(), 3, 1}}, false, o));
  AtomVoltageObject objects[8];
  uint32_t count = 0;
  CHECK(list_voltage_objects(o.image, objects, 8, &count) == AtomError::None && count == 5);
  CHECK(objects[0].type == 1 && objects[0].mode == 0 && objects[0].size == 24 && !objects[0].atomfirmware);
  CHECK(list_voltage_objects(o.image, objects, 2, &count) == AtomError::None && count == 5);   // counts past the capacity
  bool found = false;
  AtomVoltageObject obj;
  CHECK(find_voltage_object(o.image, 1, kVoltageObjGpioLut, &found, &obj) == AtomError::None && found);
  AtomGpioVoltageLut lut;
  CHECK(read_gpio_voltage_lut(o.image, obj, &lut) == AtomError::None);
  CHECK(lut.control_id == 7 && lut.count == 2 && lut.phase_delay_us == 15 && lut.gpio_mask == 0x30);
  CHECK(lut.entries[0].gpio_pattern == 0x10 && lut.entries[0].mv == 900 && lut.entries[1].gpio_pattern == 0x20 && lut.entries[1].mv == 1000);
  uint16_t mv = 0;
  CHECK(gpio_lut_voltage(lut, 0x20, &mv) && mv == 1000 && !gpio_lut_voltage(lut, 0x30, &mv));
  AtomSvid2Voltage svid;
  CHECK(read_svid2_voltage(o.image, obj, &svid) == AtomError::BadArgument);
  CHECK(find_voltage_object(o.image, 1, kVoltageObjSvid2, &found, &obj) == AtomError::None && found);
  CHECK(read_svid2_voltage(o.image, obj, &svid) == AtomError::None && svid.load_line_psi == 0x1234 && svid.svd_gpio_id == 5 && svid.svc_gpio_id == 6);
  CHECK(find_voltage_object(o.image, 4, kVoltageObjVrI2cInitSeq, &found, &obj) == AtomError::None && found);
  AtomI2cVoltage i2c;
  CHECK(read_i2c_voltage(o.image, obj, &i2c) == AtomError::None);
  CHECK(i2c.regulator_id == 9 && i2c.i2c_line == 3 && i2c.i2c_address == 0x70 && i2c.control_offset == 0x21 && i2c.flag == 1 && i2c.count == 2);
  CHECK(i2c.entries[1].first == 0x11 && i2c.entries[1].second == 860);
  CHECK(find_voltage_object(o.image, 1, kVoltageObjHighStateLeakageLut, &found, &obj) == AtomError::None && found);
  AtomLeakageVoltageLut leak;
  CHECK(read_leakage_voltage_lut(o.image, obj, &leak) == AtomError::None);
  CHECK(leak.control_id == 3 && leak.count == 2 && leak.max_voltage_level == 1200 && leak.entries[1].level == 1150 &&
        leak.entries[1].voltage_id == 0xFF02 && leak.entries[1].leakage_id == 6);
  CHECK(find_voltage_object(o.image, 1, kVoltageObjEvv, &found, &obj) == AtomError::None && found);
  AtomEvvVoltage evv;
  CHECK(read_evv_voltage(o.image, obj, &evv) == AtomError::None && evv.levels[0].sclk_10khz == 30000 && evv.levels[0].vadj_offset == 25 &&
        evv.levels[0].table_index == 1 && evv.levels[0].dpm_state == 2);
  CHECK(find_voltage_object(o.image, 2, kVoltageObjGpioLut, &found, &obj) == AtomError::None && !found);

  // A GPIO LUT of 33 entries, and one whose entries leave the object.
  {
    std::vector<uint8_t> payload = {1, 33, 0, 0, 0, 0, 0, 0};
    payload.resize(8 + 33 * 6, 0);
    Opened big;
    CHECK(open_image({{data::kVoltageObjectInfo, object(1, 0, payload), 3, 1}}, false, big));
    CHECK(find_voltage_object(big.image, 1, 0, &found, &obj) == AtomError::None && found);
    CHECK(read_gpio_voltage_lut(big.image, obj, &lut) == AtomError::TableMalformed);
    Opened cut;
    CHECK(open_image({{data::kVoltageObjectInfo, object(1, 0, {1, 3, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 5, 0}), 3, 1}}, false, cut));
    CHECK(find_voltage_object(cut.image, 1, 0, &found, &obj) == AtomError::None && found);
    CHECK(read_gpio_voltage_lut(cut.image, obj, &lut) == AtomError::TableMalformed);
  }
  // Object sizes that cannot be walked.
  {
    std::vector<uint8_t> tiny = object(1, 0, {});
    put16(tiny, 2, 3);
    Opened t;
    CHECK(open_image({{data::kVoltageObjectInfo, tiny, 3, 1}}, false, t));
    CHECK(list_voltage_objects(t.image, objects, 8, &count) == AtomError::TableMalformed);
    std::vector<uint8_t> past = object(1, 0, {1, 2, 3, 4});
    put16(past, 2, 200);
    CHECK(open_image({{data::kVoltageObjectInfo, past, 3, 1}}, false, t));
    CHECK(find_voltage_object(t.image, 9, 9, &found, &obj) == AtomError::TableMalformed);
    CHECK(open_image({{data::kVoltageObjectInfo, voltage_objects_v3(), 3, 2}}, false, t));
    CHECK(list_voltage_objects(t.image, objects, 8, &count) == AtomError::BadRevision);
  }
  // voltageobject_info 4.1.
  {
    const std::vector<uint8_t> v4 = cat({
        object(1, kVoltageObjGpioLut, cat({{2, 1, 10, 0}, le32(0xF), le32(0x3), le16(750)})),
        object(1, kVoltageObjSvid2, {1, 2, 3, 4, 5, 6, 0, 0}),
        object(5, kVoltageObjMergedPower, {1, 0, 0, 0}),
        object(4, kVoltageObjVrI2cInitSeq, cat({{9, 3, 0x70, 0x21, 1, 2, 0, 0}, le16(0x30), le16(0x40)})),
    });
    Opened f;
    CHECK(open_image({{data::kvoltageobject_info, v4, 4, 1}}, true, f));
    CHECK(find_voltage_object(f.image, 1, kVoltageObjGpioLut, &found, &obj) == AtomError::None && found && obj.atomfirmware);
    CHECK(read_gpio_voltage_lut(f.image, obj, &lut) == AtomError::None && lut.count == 1 && lut.entries[0].mv == 750 && lut.gpio_mask == 0xF);
    CHECK(find_voltage_object(f.image, 1, kVoltageObjSvid2, &found, &obj) == AtomError::None && found);
    CHECK(read_svid2_voltage(f.image, obj, &svid) == AtomError::None && svid.loadline_psi1 == 1 && svid.psi0_l_vid_threshold == 2 &&
          svid.psi0_enable == 3 && svid.max_vstep == 4 && svid.telemetry_offset == 5 && svid.telemetry_gain == 6);
    uint8_t merged = 0;
    CHECK(find_voltage_object(f.image, 5, kVoltageObjMergedPower, &found, &obj) == AtomError::None && found);
    CHECK(read_merged_voltage(f.image, obj, &merged) == AtomError::None && merged == 1);
    CHECK(find_voltage_object(f.image, 4, kVoltageObjVrI2cInitSeq, &found, &obj) == AtomError::None && found);
    CHECK(read_i2c_voltage(f.image, obj, &i2c) == AtomError::None && i2c.speed == 2 && i2c.count == 1 && i2c.entries[0].first == 0x30 &&
          i2c.entries[0].second == 0x40);
    CHECK(read_evv_voltage(f.image, obj, &evv) == AtomError::BadArgument);
  }
}

// VRAM_Info 2.1 with an MC register block at table offset 0x20: three registers (FROM_TABLE, EQU_PREV, FROM_TABLE) and a placeholder, data
// blocks of 12 bytes for modules 0 and 1, then the end marker.
struct McBlock {
  uint32_t module, clock, a, b;
};
std::vector<uint8_t> mc_table(uint8_t modules, std::initializer_list<McBlock> blocks, bool end_marker = true, uint32_t registers = 3) {
  Body b(0x20);
  b.u16(0x6, 0x20);
  b.u8(0x10, modules);
  const uint32_t index_bytes = (registers + 2) * 3;   // the registers, the placeholder, the entry the "- 1" drops
  b.u16(0x20, index_bytes);
  b.u16(0x22, 12);
  uint32_t at = 0x24;
  for (uint32_t i = 0; i < registers; ++i, at += 3) {
    b.u16(at, 0x100 + i);
    b.u8(at + 2, i % 3 == 1 ? 0 : 4);
  }
  b.u16(at, 0xFFFF);
  b.u8(at + 2, 0x80);
  at += 3;
  b.u16(at, 0);
  b.u8(at + 2, 0);
  at += 3;
  for (const McBlock& blk : blocks) {
    b.u32(at, (blk.module << 24) | blk.clock);
    b.u32(at + 4, blk.a);
    b.u32(at + 8, blk.b);
    at += 12;
  }
  if (end_marker) b.u32(at, 0);
  return b.bytes;
}

void test_mc_register_table() {
  static AtomMcRegisterTable t;
  Opened o;
  CHECK(open_image({{data::kVRAM_Info, mc_table(2, {{0, 5000, 0xA, 0xC}, {1, 6000, 0xB1, 0xB2}, {1, 9000, 1, 2}, {0, 8000, 0xD, 0xE}}), 2, 1}}, false, o));
  CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::None);
  CHECK(t.module_index == 0 && t.register_count == 3 && t.registers[0].index == 0x100 && t.registers[1].pre_reg_data == 0 &&
        t.registers[2].index == 0x102);
  CHECK(t.range_count == 2 && t.ranges[0].max_mclk_10khz == 5000 && t.ranges[1].max_mclk_10khz == 8000);
  CHECK(t.ranges[0].values[0] == 0xA && t.ranges[0].values[1] == 0xA && t.ranges[0].values[2] == 0xC);
  CHECK(t.ranges[1].values[0] == 0xD && t.ranges[1].values[1] == 0xD && t.ranges[1].values[2] == 0xE);
  CHECK(read_mc_register_table(o.image, 1u << 16, &t) == AtomError::None && t.module_index == 1 && t.range_count == 2 &&
        t.ranges[1].max_mclk_10khz == 9000 && t.ranges[0].values[2] == 0xB2);
  CHECK(read_mc_register_table(o.image, 2u << 16, &t) == AtomError::BadArgument);
  // No end marker; more than 20 ranges for the module; more than 32 registers; the wrong revision.
  CHECK(open_image({{data::kVRAM_Info, mc_table(1, {{0, 5000, 1, 2}}, false), 2, 1}}, false, o));
  CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::TableMalformed);
  {
    std::vector<McBlock> many;
    for (uint32_t i = 0; i < 21; ++i) many.push_back({0, 1000 + i, i, i});
    std::vector<uint8_t> bytes = mc_table(1, {});
    bytes.resize(bytes.size() - 4);   // drop the end marker, then add 21 blocks and the marker
    for (const McBlock& m : many) {
      const std::vector<uint8_t> w = cat({le32((m.module << 24) | m.clock), le32(m.a), le32(m.b)});
      bytes.insert(bytes.end(), w.begin(), w.end());
    }
    const std::vector<uint8_t> end = le32(0);
    bytes.insert(bytes.end(), end.begin(), end.end());
    CHECK(open_image({{data::kVRAM_Info, bytes, 2, 1}}, false, o));
    CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::TableMalformed);
    bytes.erase(bytes.end() - 16, bytes.end() - 4);   // 20 blocks
    CHECK(open_image({{data::kVRAM_Info, bytes, 2, 1}}, false, o));
    CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::None && t.range_count == 20);
  }
  CHECK(open_image({{data::kVRAM_Info, mc_table(1, {{0, 5000, 1, 2}}, true, 33), 2, 1}}, false, o));
  CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::TableMalformed);
  CHECK(open_image({{data::kVRAM_Info, mc_table(1, {{0, 5000, 1, 2}}, true, 32), 2, 1}}, false, o));
  CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::TableMalformed);   // 32 registers need a 132-byte block, not 12
  CHECK(open_image({{data::kVRAM_Info, mc_table(1, {{0, 5000, 1, 2}}), 2, 2}}, false, o));
  CHECK(read_mc_register_table(o.image, 0, &t) == AtomError::BadRevision);
  // Every declared size short of the whole table.
  const std::vector<uint8_t> full = mc_table(2, {{0, 5000, 0xA, 0xC}, {1, 6000, 0xB1, 0xB2}});
  for (uint32_t size = 4; size < full.size() + 4; ++size) {
    Opened s;
    CHECK(open_image({{data::kVRAM_Info, full, 2, 1}}, false, s));
    set_declared_size(s.bytes, data::kVRAM_Info, static_cast<uint16_t>(size));
    CHECK(s.image.open(ConstByteView(s.bytes.data(), s.bytes.size())) == AtomError::None);
    CHECK(read_mc_register_table(s.image, 0, &t) == AtomError::TableMalformed);
  }
}

std::vector<uint8_t> profiling_v21() {
  Body b(17);
  b.u8(0x4, 3);
  b.u16(0x5, 0x20);   // bins
  b.u8(0x7, 2);
  b.u16(0x8, 0x26);   // VDDC ids
  b.u16(0xA, 0x2A);   // VDDC levels (3 x 2)
  b.u8(0xC, 1);
  b.u16(0xD, 0x36);   // VDDCI ids
  b.u16(0xF, 0x38);   // VDDCI levels (3 x 1)
  const uint16_t bins[] = {100, 200, 300}, vddc_ids[] = {0xFF01, 0xFF02}, levels[] = {900, 950, 1000, 1050, 1100, 1150}, vddci_levels[] = {800, 810, 820};
  for (uint32_t i = 0; i < 3; ++i) b.u16(0x20 + 2 * i, bins[i]);
  for (uint32_t i = 0; i < 2; ++i) b.u16(0x26 + 2 * i, vddc_ids[i]);
  for (uint32_t i = 0; i < 6; ++i) b.u16(0x2A + 2 * i, levels[i]);
  b.u16(0x36, 0xFF01);
  for (uint32_t i = 0; i < 3; ++i) b.u16(0x38 + 2 * i, vddci_levels[i]);
  return b.bytes;
}

void test_profiling() {
  Opened o;
  CHECK(open_image({{data::kASIC_ProfilingInfo, profiling_v21(), 2, 1}}, false, o));
  uint16_t mv = 7;
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF02, 150, &mv) == AtomError::None && mv == 1050);   // the first bin >= the id: level[bin x ids + column]
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF02, 200, &mv) == AtomError::None && mv == 1050);
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF02, 201, &mv) == AtomError::None && mv == 1150);
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF01, 50, &mv) == AtomError::None && mv == 900);
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF01, 400, &mv) == AtomError::None && mv == 0);
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF05, 50, &mv) == AtomError::None && mv == 0);
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddci, 0xFF01, 250, &mv) == AtomError::None && mv == 820);
  CHECK(is_virtual_voltage_id(0xFF01) && is_virtual_voltage_id(0xFF08) && !is_virtual_voltage_id(0xFF09) && !is_virtual_voltage_id(1100));
  CHECK(open_image({{data::kASIC_ProfilingInfo, profiling_v21(), 1, 1}}, false, o));
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF02, 150, &mv) == AtomError::None && mv == 0);
  CHECK(open_image({{data::kASIC_ProfilingInfo, profiling_v21(), 2, 2}}, false, o));
  CHECK(leakage_voltage(o.image, AtomLeakageRail::Vddc, 0xFF02, 150, &mv) == AtomError::BadRevision);
  // The level array cut off by the declared size.
  for (uint32_t size = 4; size < 0x36; ++size) {
    Opened s;
    CHECK(open_image({{data::kASIC_ProfilingInfo, profiling_v21(), 2, 1}}, false, s));
    set_declared_size(s.bytes, data::kASIC_ProfilingInfo, static_cast<uint16_t>(size));
    CHECK(s.image.open(ConstByteView(s.bytes.data(), s.bytes.size())) == AtomError::None);
    const AtomError e = leakage_voltage(s.image, AtomLeakageRail::Vddc, 0xFF02, 250, &mv);
    CHECK(e == AtomError::TableMalformed || (e == AtomError::None && mv == 1150 && size >= 0x36));
  }
  // VDDC ranges.
  struct Rev { uint8_t frev, crev; uint32_t size, max_at, min_at; AtomVddcUnit unit; };
  for (Rev r : {Rev{3, 3, 224, 0xC, 0x10, AtomVddcUnit::QuarterMillivolt}, Rev{3, 6, 268, 0x4, 0x8, AtomVddcUnit::HundredthMillivolt},
                Rev{4, 1, 136, 0x4, 0x8, AtomVddcUnit::Unspecified}, Rev{4, 2, 210, 0x4, 0x8, AtomVddcUnit::Unspecified}}) {
    Body b(r.size);
    b.u32(r.max_at, 5000);
    b.u32(r.min_at, 3000);
    Opened p;
    CHECK(open_image({{data::kASIC_ProfilingInfo, b.bytes, r.frev, r.crev}}, r.frev == 4, p));
    AtomVddcRange range;
    CHECK(vddc_range(p.image, &range) == AtomError::None && range.max == 5000 && range.min == 3000 && range.unit == r.unit);
  }
  AtomVddcRange range;
  CHECK(open_image({{data::kASIC_ProfilingInfo, Body(100).bytes, 3, 1}}, false, o));
  CHECK(vddc_range(o.image, &range) == AtomError::BadRevision);
  CHECK(open_image({{data::kASIC_ProfilingInfo, Body(8).bytes, 3, 3}}, false, o));
  CHECK(vddc_range(o.image, &range) == AtomError::TableMalformed);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.4

// A pre-PPLib mode entry of `size` bytes in layout `layout`.
std::vector<uint8_t> mode(uint32_t layout, uint32_t misc, uint32_t misc2, uint32_t sclk, uint32_t mclk, uint8_t drop, uint8_t vddci = 0) {
  std::vector<uint8_t> e(layout == 3 ? 22 : 21, 0);
  put32(e, 0, misc);
  if (layout == 1) {
    put16(e, 0xC, sclk);
    put16(e, 0xE, mclk);
  } else {
    put32(e, 4, misc2);
    put32(e, 8, sclk);
    put32(e, 0xC, mclk);
  }
  e[0x10] = drop;
  e[0x11] = 60;
  e[0x12] = 10;
  e[0x13] = 90;
  e[0x14] = 16;
  if (layout == 3) e[0x15] = vddci;
  return e;
}
std::vector<uint8_t> powerplay(uint8_t entry_size, std::vector<std::vector<uint8_t>> modes, uint8_t count_override = 0) {
  std::vector<uint8_t> body = {1, 3, 0, 0x98, entry_size, static_cast<uint8_t>(count_override ? count_override : modes.size())};
  for (const std::vector<uint8_t>& m : modes) body.insert(body.end(), m.begin(), m.end());
  return body;
}

void test_legacy_powerplay() {
  using T = AtomPowerStateType;
  {
    Opened o;
    CHECK(open_image({{data::kPowerPlayInfo,
                       powerplay(21, {mode(2, 0x40000 | 0x4, 0, 30000, 40000, 5), mode(2, 0, 0, 0, 40000, 1),
                                      mode(2, 0x08000000 | 0x80 | 0x1000, 0, 60000, 80000, 2), mode(2, 0x8000 | 0x800, 0, 50000, 80000, 3)}),
                       2, 1}},
                     false, o));
    AtomLegacyPowerPlay p;
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::None);
    CHECK(p.layout == 2 && p.count == 3 && p.thermal_controller == 1 && p.thermal_i2c_line == 3 && p.thermal_i2c_address == 0x4C);
    const AtomLegacyPowerMode& m0 = p.modes[0];
    CHECK(m0.type == T::PowerSave && m0.voltage == AtomModeVoltage::Gpio && m0.voltage_index == 5 && !m0.gpio_active_high && m0.no_display_only &&
          m0.single_display_only && m0.sclk_10khz == 30000 && m0.pcie_lanes == 16 && m0.panel_refresh_rate == 60);
    const AtomLegacyPowerMode& m1 = p.modes[1];
    CHECK(m1.type == T::Performance && m1.voltage == AtomModeVoltage::Vddc && m1.voltage_index == 2 && !m1.single_display_only &&
          !m1.no_display_only && !m1.vddci_control);
    const AtomLegacyPowerMode& m2 = p.modes[2];
    CHECK(m2.type == T::Default && m2.default_state && m2.voltage == AtomModeVoltage::None && p.default_index == 2 && m2.misc == (0x8000u | 0x800u));
  }
  // No default: the last kept mode becomes it, unrestricted, its misc cleared. AC lite overrides an earlier type.
  {
    Opened o;
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(21, {mode(2, 0x8, 0, 1, 1, 4), mode(2, 0x800, 0x1, 2, 2, 0), mode(2, 0x1000, 0, 3, 3, 0)}), 2, 1}},
                     false, o));
    AtomLegacyPowerPlay p;
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::None && p.count == 3);
    CHECK(p.modes[0].voltage == AtomModeVoltage::Gpio && p.modes[0].gpio_active_high && p.modes[0].no_display_only);
    CHECK(p.modes[1].type == T::Balanced);
    CHECK(p.default_index == 2 && p.modes[2].default_state && p.modes[2].type == T::Default && !p.modes[2].single_display_only &&
          p.modes[2].misc == 0 && p.modes[2].misc2 == 0);
  }
  // V3 (22 bytes) with the VDDCI id; V1 with u16 clocks; the frev rule for 21-byte entries.
  {
    Opened o;
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(22, {mode(3, 0x8000 | 0x80, 0x20, 70000, 90000, 3, 9)}), 3, 1}}, false, o));
    AtomLegacyPowerPlay p;
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::None && p.layout == 3 && p.count == 1);
    CHECK(p.modes[0].vddci_control && p.modes[0].vddci_index == 9 && p.modes[0].voltage_index == 3 && !p.modes[0].no_display_only);
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(21, {mode(1, 0x8000, 0, 30000, 40000, 0)}), 1, 1}}, false, o));
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::None && p.layout == 1 && p.modes[0].sclk_10khz == 30000 && p.modes[0].mclk_10khz == 40000);
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(21, {mode(2, 0, 0, 30000, 40000, 0)}), 3, 1}}, false, o));
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::None && p.layout == 2);
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(20, {mode(2, 0, 0, 1, 1, 0)}), 2, 1}}, false, o));
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::TableMalformed);
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(21, {mode(2, 0, 0, 1, 1, 0)}), 4, 1}}, false, o));
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::BadRevision);
  }
  // At most eight entries are read; a count beyond the table's bytes is malformed.
  {
    std::vector<std::vector<uint8_t>> nine;
    for (uint32_t i = 0; i < 9; ++i) nine.push_back(mode(2, 0, 0, 100 + i, 100, 0));
    Opened o;
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(21, nine), 2, 1}}, false, o));
    AtomLegacyPowerPlay p;
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::None && p.count == 8 && p.modes[7].sclk_10khz == 107);
    CHECK(open_image({{data::kPowerPlayInfo, powerplay(21, {mode(2, 0, 0, 1, 1, 0)}, 2), 2, 1}}, false, o));
    CHECK(read_legacy_power_modes(o.image, &p) == AtomError::TableMalformed);
  }
}

// A PPLib frev 5 table (header version 5) with every pointed-to table.
std::vector<uint8_t> pplib_v5(uint16_t table_size = 88) {
  Body b(0x60);
  b.u8(0x04, 1);           // data revision
  b.u8(0x05, 2);           // states
  b.u8(0x06, 3);           // state entry size: non-clock index + 2 levels
  b.u8(0x07, 16);          // clock info size (Evergreen)
  b.u8(0x08, 24);          // non-clock size
  b.u16(0x09, 0x60);       // state array
  b.u16(0x0B, 0x70);       // clock info array
  b.u16(0x0D, 0xA0);       // non-clock array
  b.u16(0x0F, 7);
  b.u16(0x11, 8);
  b.u16(0x13, table_size);
  b.u32(0x15, 0x00040000);  // NEW_CAC_VOLTAGE
  b.u8(0x19, 0x0C); b.u8(0x1A, 2); b.u8(0x1B, 0x9A); b.u8(0x1C, 0x02); b.u8(0x1D, 5); b.u8(0x1E, 30); b.u8(0x20, 1);   // thermal controller
  b.u16(0x21, 0x70);
  b.u16(0x23, 0xA0);
  b.u8(0x25, 0);
  b.u16(0x28, 7);           // format id
  b.u16(0x2A, 0xD0);        // fan table
  b.u16(0x2C, 0xF0);        // extended header
  b.u32(0x2E, 0x1111);
  b.u32(0x32, 0x2222);
  b.u16(0x36, 0x110);       // VDDC on SCLK
  b.u16(0x3C, 0x120);       // max on DC
  b.u16(0x3E, 0x130);       // phase shedding
  b.u32(0x42, 150);
  b.u16(0x4E, 0x140);       // CAC leakage
  b.u16(0x56, 9);
  // States.
  b.u8(0x60, 0); b.u8(0x61, 0); b.u8(0x62, 1);
  b.u8(0x63, 1); b.u8(0x64, 1); b.u8(0x65, 2);
  // Clock infos (Evergreen): sclk low/high, mclk low/high, vddc, vddci, flags.
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t at = 0x70 + 16 * i, sclk = 0x10000 + 1000 * i, mclk = 0x20000 + 2000 * i;
    b.u16(at, sclk & 0xFFFF); b.u8(at + 2, sclk >> 16); b.u16(at + 3, mclk & 0xFFFF); b.u8(at + 5, mclk >> 16);
    b.u16(at + 6, 900 + i); b.u16(at + 8, 800 + i); b.u32(at + 12, i);
  }
  // Non-clock infos.
  b.u16(0xA0, 0x0008 | 1); b.u32(0xA4, 0x1 | (15u << 3)); b.u16(0xA9, 2); b.u32(0xAB, 5000); b.u32(0xAF, 6000);
  b.u16(0xB8, 5);
  // Fan table, format 3.
  b.u8(0xD0, 3); b.u8(0xD1, 2); b.u16(0xD2, 4500); b.u16(0xD4, 6500); b.u16(0xD6, 8500); b.u16(0xD8, 30); b.u16(0xDA, 60); b.u16(0xDC, 90);
  b.u16(0xDE, 10900); b.u8(0xE0, 1); b.u16(0xE1, 255); b.u16(0xE3, 4836);
  // Extended header: usSize 0x14 covers up to the ACP offset.
  b.u16(0xF0, 0x14); b.u32(0xF2, 120000); b.u32(0xF6, 150000); b.u16(0xFE, 0x150); b.u16(0x102, 0x160);
  b.u16(0x106, 0x170);   // SclkVddgfx: beyond usSize, so not read
  // VDDC on SCLK: 2 records.
  b.u8(0x110, 2); b.u16(0x111, 0x3000); b.u8(0x113, 1); b.u16(0x114, 900); b.u16(0x116, 0x4000); b.u8(0x118, 1); b.u16(0x119, 1000);
  // Max on DC: 1 record.
  b.u8(0x120, 1); b.u16(0x121, 0x5000); b.u8(0x123, 2); b.u16(0x124, 0x6000); b.u8(0x126, 3); b.u16(0x127, 1100); b.u16(0x129, 950);
  // Phase shedding: 1 record.
  b.u8(0x130, 1); b.u16(0x131, 1150); b.u16(0x133, 0x7000); b.u8(0x135, 4); b.u16(0x136, 0x8000); b.u8(0x138, 5);
  // CAC leakage (new format): 1 record.
  b.u8(0x140, 1); b.u16(0x141, 1); b.u16(0x143, 2); b.u16(0x145, 3);
  // SAMU: revid, 1 record; ACP: revid, 2 records (the second cut by nothing).
  b.u8(0x150, 0); b.u8(0x151, 1); b.u16(0x152, 1200); b.u16(0x154, 0x9000); b.u8(0x156, 6);
  b.u8(0x160, 0); b.u8(0x161, 2); b.u16(0x162, 1210); b.u16(0x164, 0x9100); b.u8(0x166, 7); b.u16(0x167, 1220); b.u16(0x169, 0x9200); b.u8(0x16B, 8);
  b.u8(0x170, 1);
  return b.bytes;
}

void test_pplib_v5() {
  Opened o;
  CHECK(open_image({{data::kPowerPlayInfo, pplib_v5(), 5, 1}}, false, o));
  AmdAtomPowerPlay pp;
  CHECK(pp.open(o.image) == AtomError::None);
  const AtomPplibHeader& h = pp.header();
  CHECK(h.header_version == 5 && h.frev == 5 && h.state_count == 2 && h.platform_caps == 0x40000 && h.format_id == 7 && h.golden_pp_id == 0x1111 &&
        h.golden_revision == 0x2222 && h.tdp_limit == 150 && h.load_line_slope == 9 && h.boot_clock_info == 0x70 && h.voltage_time == 8);
  CHECK(h.thermal.type == 0x0C && h.thermal.i2c_line == 2 && h.thermal.i2c_address == 0x9A && h.thermal.has_fan() && h.thermal.tach_pulses_per_revolution() == 2 &&
        h.thermal.fan_min_rpm == 5 && h.thermal.fan_max_rpm == 30 && h.thermal.flags == 1);
  CHECK(pp.state_count() == 2);
  AtomPplibState s;
  CHECK(pp.state(1, &s) == AtomError::None && s.non_clock_index == 1 && s.level_count == 2 && s.clock_indices[0] == 1 && s.clock_indices[1] == 2);
  CHECK(pp.state(2, &s) == AtomError::BadArgument);
  AtomPplibNonClockInfo n;
  CHECK(pp.non_clock_info(0, &n) == AtomError::None && n.boot() && n.ui_class() == 1 && n.single_display_only() && n.pcie_lanes() == 16 &&
        n.classification2 == 2 && n.vclk == 5000 && n.dclk == 6000);
  CHECK(pp.non_clock_info(1, &n) == AtomError::None && n.classification == 5 && !n.boot());
  AtomPplibClockInfo c;
  CHECK(pp.clock_info(2, AtomPplibClockKind::Evergreen, &c) == AtomError::None && c.sclk_10khz == 0x10000 + 2000 && c.mclk_10khz == 0x20000 + 4000 &&
        c.vddc == 902 && c.vddci == 802 && c.flags == 2);
  CHECK(pp.clock_info(0, AtomPplibClockKind::SouthernIslands, &c) == AtomError::None && c.pcie_gen == 0 && c.vddci == 800);
  CHECK(pp.clock_info(0, AtomPplibClockKind::Rs780, &c) == AtomError::TableMalformed);   // 20 bytes do not fit a 16-byte stride
  CHECK(pp.clock_info(1, AtomPplibClockKind::Carrizo, &c) == AtomError::None && c.index == lo(0x10000 + 1000));
  AtomFanTable fan;
  CHECK(pp.fan_table(&fan) == AtomError::None && fan.format == 3 && fan.t_hyst == 2 && fan.t_min == 4500 && fan.pwm_high == 90 && fan.t_max == 10900 &&
        fan.control_mode == 1 && fan.pwm_max == 255 && fan.output_sensitivity == 4836 && fan.rpm_max == 0);
  AtomPplibExtendedHeader ext;
  CHECK(pp.extended_header(&ext) == AtomError::None && ext.size == 0x14 && ext.max_sclk_10khz == 120000 && ext.max_mclk_10khz == 150000 &&
        ext.samu == 0x150 && ext.acp == 0x160 && ext.power_tune == 0 && ext.sclk_vddgfx == 0);
  static AtomClockVoltageTable t;
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::VddcOnSclk, &t) == AtomError::None && t.count == 2 && t.records[0].clock_10khz == 0x13000 &&
        t.records[1].voltage == 1000);
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::MaxOnDc, &t) == AtomError::None && t.count == 1 && t.records[0].clock_10khz == 0x25000 &&
        t.records[0].mclk_10khz == 0x36000 && t.records[0].voltage == 1100 && t.records[0].vddci == 950);
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::PhaseShedding, &t) == AtomError::None && t.records[0].voltage == 1150 &&
        t.records[0].clock_10khz == 0x47000 && t.records[0].mclk_10khz == 0x58000);
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::Samu, &t) == AtomError::None && t.count == 1 && t.records[0].voltage == 1200 &&
        t.records[0].clock_10khz == 0x69000);
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::Acp, &t) == AtomError::None && t.count == 2 && t.records[1].clock_10khz == 0x89200);
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::VddciOnMclk, &t) == AtomError::TableMissing);
  CHECK(pp.clock_voltage_table(AtomPplibTableKind::SclkVddgfx, &t) == AtomError::TableMissing);
  static AtomCacLeakageTable cac;
  CHECK(pp.cac_leakage_table(&cac) == AtomError::None && cac.count == 1 && cac.new_format && cac.records[0].vddc1 == 1 && cac.records[0].vddc3 == 3);

  // usTableSize selects the header revision: 46 bytes is POWERPLAYTABLE3, so the 4/5 tables are not there.
  Opened o3;
  CHECK(open_image({{data::kPowerPlayInfo, pplib_v5(46), 4, 1}}, false, o3));
  AmdAtomPowerPlay p3;
  CHECK(p3.open(o3.image) == AtomError::None && p3.header().header_version == 3 && p3.header().golden_pp_id == 0);
  CHECK(p3.clock_voltage_table(AtomPplibTableKind::VddcOnSclk, &t) == AtomError::TableMissing && p3.cac_leakage_table(&cac) == AtomError::TableMissing);
  CHECK(p3.fan_table(&fan) == AtomError::None);
  Opened o1;
  CHECK(open_image({{data::kPowerPlayInfo, pplib_v5(37), 4, 1}}, false, o1));
  AmdAtomPowerPlay p1;
  CHECK(p1.open(o1.image) == AtomError::None && p1.header().header_version == 1 && p1.fan_table(&fan) == AtomError::TableMissing &&
        p1.extended_header(&ext) == AtomError::TableMissing);

  // Revisions and broken headers.
  AmdAtomPowerPlay bad;
  CHECK(open_image({{data::kPowerPlayInfo, pplib_v5(), 3, 1}}, false, o));
  CHECK(bad.open(o.image) == AtomError::BadRevision);
  CHECK(bad.state(0, &s) == AtomError::NotOpen && bad.state_count() == 0);
  std::vector<uint8_t> zero = pplib_v5();
  zero[0x07 - 4] = 0;
  CHECK(open_image({{data::kPowerPlayInfo, zero, 5, 1}}, false, o));
  CHECK(bad.open(o.image) == AtomError::TableMalformed);
  for (uint32_t size = 4; size < 0x25; ++size) {
    Opened s5;
    CHECK(open_image({{data::kPowerPlayInfo, pplib_v5(), 5, 1}}, false, s5));
    set_declared_size(s5.bytes, data::kPowerPlayInfo, static_cast<uint16_t>(size));
    CHECK(s5.image.open(ConstByteView(s5.bytes.data(), s5.bytes.size())) == AtomError::None);
    CHECK(bad.open(s5.image) == AtomError::TableMalformed);
  }
}

// The extended-header sub-tables: VCE, UVD, PPM, PowerTune, VQ budgeting (15.4).
std::vector<uint8_t> pplib_ext(uint8_t powertune_rev = 1) {
  std::vector<uint8_t> v5 = pplib_v5();
  Body b(4);
  b.bytes = v5;
  b.u16(0xF0, 0x1A);   // usSize covers every offset up to VQ budgeting
  b.u16(0xFA, 0x180); b.u16(0xFC, 0x1C0); b.u16(0x100, 0x1E0); b.u16(0x104, 0x210); b.u16(0x108, 0x230);
  // VCE: revid 1, 2 clocks, 2 limits, 1 state.
  b.u8(0x180, 1); b.u8(0x181, 2);
  b.u16(0x182, 0x0203); b.u8(0x184, 1); b.u16(0x185, 0x0506); b.u8(0x187, 4);
  b.u16(0x188, 0x2000); b.u8(0x18A, 0); b.u16(0x18B, 0x3000); b.u8(0x18D, 0);
  b.u8(0x18E, 2); b.u16(0x18F, 900); b.u8(0x191, 1); b.u16(0x192, 950); b.u8(0x194, 0);
  b.u8(0x195, 1); b.u8(0x196, 1); b.u8(0x197, 0x41);
  // UVD: revid 0, 1 clock, 1 limit.
  b.u8(0x1C0, 0); b.u8(0x1C1, 1); b.u16(0x1C2, 0x2345); b.u8(0x1C4, 1); b.u16(0x1C5, 0x789A); b.u8(0x1C7, 6);
  b.u8(0x1C8, 1); b.u16(0x1C9, 1000); b.u8(0x1CB, 0);
  // PPM.
  b.u8(0x1E0, 1); b.u8(0x1E1, 2); b.u16(0x1E2, 4);
  for (uint32_t i = 0; i < 8; ++i) b.u32(0x1E4 + 4 * i, 10 + i);
  // PowerTune.
  b.u8(0x210, powertune_rev);
  for (uint32_t i = 0; i < 7; ++i) b.u16(0x211 + 2 * i, 100 + i);
  b.u16(0x21F, 255); b.u16(0x221, 105);
  // VQ budgeting: 2 records.
  b.u8(0x230, 0); b.u8(0x231, 2);
  for (uint32_t r = 0; r < 2; ++r) {
    const uint32_t at = 0x232 + 25 * r;
    for (uint32_t i = 0; i < 6; ++i) b.u32(at + 4 * i, 1000 * (r + 1) + i);
    b.u8(at + 24, static_cast<uint8_t>(7 + r));
  }
  return b.bytes;
}

void test_pplib_ext_tables() {
  Opened o;
  CHECK(open_image({{data::kPowerPlayInfo, pplib_ext(), 5, 1}}, false, o));
  AmdAtomPowerPlay pp;
  CHECK(pp.open(o.image) == AtomError::None);
  static AtomPplibVceTable vce;
  CHECK(pp.vce_table(&vce) == AtomError::None && vce.revision == 1 && vce.clock_count == 2 && vce.clocks[0].evclk_10khz == 0x10203 &&
        vce.clocks[0].ecclk_10khz == 0x40506 && vce.clocks[1].evclk_10khz == 0x2000);
  CHECK(vce.limit_count == 2 && vce.limits[0].voltage == 900 && vce.limits[0].clock_index == 1 && vce.limits[0].ecclk_10khz == 0x3000 &&
        vce.limits[1].evclk_10khz == 0x10203);
  CHECK(vce.state_count == 1 && vce.states[0].vce_clock_index == 1 && vce.states[0].clock_info_index == 0x41 && vce.states[0].evclk_10khz == 0x2000);
  static AtomPplibUvdTable uvd;
  CHECK(pp.uvd_table(&uvd) == AtomError::None && uvd.revision == 0 && uvd.clock_count == 1 && uvd.clocks[0].vclk_10khz == 0x12345 &&
        uvd.clocks[0].dclk_10khz == 0x6789A && uvd.limit_count == 1 && uvd.limits[0].voltage == 1000 && uvd.limits[0].dclk_10khz == 0x6789A);
  AtomPplibPpm ppm;
  CHECK(pp.ppm_table(&ppm) == AtomError::None && ppm.revision == 1 && ppm.ppm_design == 2 && ppm.cpu_core_number == 4 && ppm.platform_tdp == 10 &&
        ppm.small_ac_platform_tdp == 11 && ppm.platform_tdc == 12 && ppm.small_ac_platform_tdc == 13 && ppm.apu_tdp == 14 && ppm.dgpu_tdp == 15 &&
        ppm.dgpu_ulv_power == 16 && ppm.tj_max == 17);
  AtomPplibPowerTune pt;
  CHECK(pp.power_tune_table(&pt) == AtomError::None && pt.revision == 1 && pt.tdp == 100 && pt.configurable_tdp == 101 && pt.tdc == 102 &&
        pt.battery_power_limit == 103 && pt.small_power_limit == 104 && pt.low_cac_leakage == 105 && pt.high_cac_leakage == 106 && pt.has_v1 &&
        pt.maximum_power_delivery_limit == 255 && pt.tj_max == 105);
  static AtomPplibVqBudgeting vq;
  CHECK(pp.vq_budgeting_table(&vq) == AtomError::None && vq.count == 2 && vq.records[0].device_id == 1000 &&
        vq.records[0].sustainable_soc_power_limit_high == 1002 && vq.records[1].disp_sclk == 2005 && vq.records[1].disp_config == 8);
  // Revision 0 PowerTune has no V1 fields.
  {
    Opened o0;
    CHECK(open_image({{data::kPowerPlayInfo, pplib_ext(0), 5, 1}}, false, o0));
    AmdAtomPowerPlay p0;
    CHECK(p0.open(o0.image) == AtomError::None && p0.power_tune_table(&pt) == AtomError::None && !pt.has_v1 && pt.maximum_power_delivery_limit == 0 &&
          pt.high_cac_leakage == 106);
  }
  // usSize 0x14 (pplib_v5): VCE and PPM offsets are 0, PowerTune and VQ beyond usSize.
  {
    Opened o5;
    CHECK(open_image({{data::kPowerPlayInfo, pplib_v5(), 5, 1}}, false, o5));
    AmdAtomPowerPlay p5;
    CHECK(p5.open(o5.image) == AtomError::None);
    CHECK(p5.vce_table(&vce) == AtomError::TableMissing && p5.uvd_table(&uvd) == AtomError::TableMissing && p5.ppm_table(&ppm) == AtomError::TableMissing &&
          p5.power_tune_table(&pt) == AtomError::TableMissing && p5.vq_budgeting_table(&vq) == AtomError::TableMissing);
  }
  // A limit naming a clock past the array, a state likewise, and a count past the table: malformed, and nothing reported.
  for (int c = 0; c < 4; ++c) {
    std::vector<uint8_t> t = pplib_ext();
    if (c == 0) t[0x191 - 4] = 2;
    if (c == 1) t[0x196 - 4] = 5;
    if (c == 2) t[0x1C1 - 4] = 200;
    if (c == 3) t[0x231 - 4] = 200;
    Opened ob;
    CHECK(open_image({{data::kPowerPlayInfo, t, 5, 1}}, false, ob));
    AmdAtomPowerPlay pb;
    CHECK(pb.open(ob.image) == AtomError::None);
    if (c <= 1) CHECK(pb.vce_table(&vce) == AtomError::TableMalformed && vce.clock_count == 0 && vce.limit_count == 0 && vce.state_count == 0);
    if (c == 2) CHECK(pb.uvd_table(&uvd) == AtomError::TableMalformed && uvd.clock_count == 0);
    if (c == 3) CHECK(pb.vq_budgeting_table(&vq) == AtomError::TableMalformed && vq.count == 0);
  }
  // Every truncation of the table.
  const std::vector<uint8_t> full = pplib_ext();
  for (size_t len = 0x110; len < full.size(); ++len) {
    std::vector<uint8_t> t(full.begin(), full.begin() + static_cast<long>(len));
    Opened ot;
    if (!open_image({{data::kPowerPlayInfo, t, 5, 1}}, false, ot)) continue;
    AmdAtomPowerPlay pt2;
    if (pt2.open(ot.image) != AtomError::None) continue;
    const AtomError a = pt2.vce_table(&vce), u = pt2.uvd_table(&uvd), p = pt2.ppm_table(&ppm), w = pt2.power_tune_table(&pt), q = pt2.vq_budgeting_table(&vq);
    CHECK((a == AtomError::None) == (len >= 0x198 - 4) && (u == AtomError::None) == (len >= 0x1CC - 4) && (p == AtomError::None) == (len >= 0x204 - 4) &&
          (w == AtomError::None) == (len >= 0x223 - 4) && (q == AtomError::None) == (len >= 0x264 - 4));
  }
  AmdAtomPowerPlay closed;
  CHECK(closed.vce_table(&vce) == AtomError::NotOpen && closed.power_tune_table(&pt) == AtomError::NotOpen);
}

// frev 6: variable-length states, counted clock and non-clock arrays.
std::vector<uint8_t> pplib_v6() {
  Body b(0x40);
  b.u8(0x05, 0); b.u8(0x06, 0); b.u8(0x07, 0); b.u8(0x08, 0);
  b.u16(0x09, 0x40); b.u16(0x0B, 0x50); b.u16(0x0D, 0x80);
  b.u16(0x13, 37);
  // StateArray: 3 states of 1, 3 and 0 levels.
  b.u8(0x40, 3);
  b.u8(0x41, 1); b.u8(0x42, 0); b.u8(0x43, 0);
  b.u8(0x44, 3); b.u8(0x45, 1); b.u8(0x46, 0); b.u8(0x47, 1); b.u8(0x48, 2);
  b.u8(0x49, 0); b.u8(0x4A, 1);
  // ClockInfoArray: 3 entries of 9 bytes (CI).
  b.u8(0x50, 3); b.u8(0x51, 9);
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t at = 0x52 + 9 * i;
    b.u16(at, 0x1000 * (i + 1)); b.u8(at + 2, 1); b.u16(at + 3, 0x2000); b.u8(at + 5, 2); b.u8(at + 6, static_cast<uint8_t>(i)); b.u16(at + 7, 16);
  }
  // NonClockInfoArray: 2 entries of 24 bytes.
  b.u8(0x80, 2); b.u8(0x81, 24);
  b.u16(0x82, 0x8); b.u16(0x82 + 24, 0x3);
  b.u8(0x82 + 47, 0);
  return b.bytes;
}

void test_pplib_v6() {
  Opened o;
  CHECK(open_image({{data::kPowerPlayInfo, pplib_v6(), 6, 1}}, false, o));
  AmdAtomPowerPlay pp;
  CHECK(pp.open(o.image) == AtomError::None);
  CHECK(pp.state_count() == 3 && pp.header().clock_info_count == 3 && pp.header().clock_info_stride == 9 && pp.header().non_clock_count == 2);
  AtomPplibState s;
  CHECK(pp.state(0, &s) == AtomError::None && s.level_count == 1 && s.non_clock_index == 0 && s.clock_indices[0] == 0);
  CHECK(pp.state(1, &s) == AtomError::None && s.level_count == 3 && s.non_clock_index == 1 && s.clock_indices[2] == 2);
  CHECK(pp.state(2, &s) == AtomError::None && s.level_count == 0 && s.non_clock_index == 1);
  AtomPplibClockInfo c;
  CHECK(pp.clock_info(2, AtomPplibClockKind::SeaIslands, &c) == AtomError::None && c.sclk_10khz == 0x13000 && c.mclk_10khz == 0x22000 &&
        c.pcie_gen == 2 && c.pcie_lanes == 16);
  CHECK(pp.clock_info(3, AtomPplibClockKind::SeaIslands, &c) == AtomError::BadArgument);
  CHECK(pp.clock_info(0, AtomPplibClockKind::Evergreen, &c) == AtomError::TableMalformed);
  AtomPplibNonClockInfo n;
  CHECK(pp.non_clock_info(0, &n) == AtomError::None && n.boot());
  CHECK(pp.non_clock_info(1, &n) == AtomError::None && n.classification == 3);
  CHECK(pp.non_clock_info(2, &n) == AtomError::BadArgument);
  // A state array whose levels run past the table.
  std::vector<uint8_t> bytes = pplib_v6();
  bytes[0x44 - 4] = 200;
  CHECK(open_image({{data::kPowerPlayInfo, bytes, 6, 1}}, false, o));
  CHECK(pp.open(o.image) == AtomError::None);
  CHECK(pp.state(1, &s) == AtomError::TableMalformed && pp.state(2, &s) == AtomError::TableMalformed);

  AtomFirmwareInfo info;
  info.boot_values_present = true;
  info.boot_sclk_10khz = 30000;
  info.boot_mclk_10khz = 40000;
  AtomDefaultPowerState d;
  CHECK(default_power_state(info, &d) == AtomError::None && d.sclk_10khz == 30000 && d.mclk_10khz == 40000 && d.pcie_lanes == 16 &&
        d.voltage == AtomModeVoltage::None);
  info.boot_mclk_10khz = 0;
  CHECK(default_power_state(info, &d) == AtomError::NoClocks);
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void read_everything(const AmdAtomImage& image) {
  AtomGfxConfig g;
  (void)read_gfx_config(image, &g);
  AtomSpreadSpectrum ss;
  bool found = false;
  for (uint8_t id = 1; id <= 11; ++id) {
    if (find_internal_ss(image, static_cast<AtomSsClock>(id), 15000, 0x18, &found, &ss) == AtomError::None && found) {
      (void)apply_integrated_ss_override(image, &ss);
    }
  }
  (void)find_ppll_ss_for_dp(image, false, &found, &ss);
  AtomVoltageObject objects[16];
  uint32_t count = 0;
  if (list_voltage_objects(image, objects, 16, &count) == AtomError::None) {
    for (uint32_t i = 0; i < count && i < 16; ++i) {
      static AtomGpioVoltageLut lut;
      static AtomI2cVoltage i2c;
      static AtomLeakageVoltageLut leak;
      AtomSvid2Voltage svid;
      AtomEvvVoltage evv;
      uint8_t merged = 0;
      (void)read_gpio_voltage_lut(image, objects[i], &lut);
      (void)read_i2c_voltage(image, objects[i], &i2c);
      (void)read_leakage_voltage_lut(image, objects[i], &leak);
      (void)read_svid2_voltage(image, objects[i], &svid);
      (void)read_evv_voltage(image, objects[i], &evv);
      (void)read_merged_voltage(image, objects[i], &merged);
      CHECK(lut.count <= kMaxGpioVoltageEntries);
    }
  }
  static AtomMcRegisterTable mc;
  if (read_mc_register_table(image, 0, &mc) == AtomError::None) CHECK(mc.register_count <= kMaxMcRegisters && mc.range_count <= kMaxMcRanges);
  uint16_t mv = 0;
  (void)leakage_voltage(image, AtomLeakageRail::Vddc, 0xFF02, 150, &mv);
  AtomVddcRange range;
  (void)vddc_range(image, &range);
  AtomLegacyPowerPlay legacy_pp;
  if (read_legacy_power_modes(image, &legacy_pp) == AtomError::None) CHECK(legacy_pp.count <= kMaxLegacyPowerModes);
  AmdAtomPowerPlay pp;
  if (pp.open(image) == AtomError::None) {
    for (uint32_t i = 0; i < pp.state_count(); ++i) {
      AtomPplibState s;
      if (pp.state(i, &s) != AtomError::None) continue;
      AtomPplibNonClockInfo n;
      (void)pp.non_clock_info(s.non_clock_index, &n);
      for (uint32_t l = 0; l < s.level_count; ++l) {
        AtomPplibClockInfo c;
        (void)pp.clock_info(s.clock_indices[l], AtomPplibClockKind::Evergreen, &c);
      }
    }
    AtomFanTable fan;
    (void)pp.fan_table(&fan);
    static AtomClockVoltageTable t;
    for (uint8_t k = 0; k <= static_cast<uint8_t>(AtomPplibTableKind::Acp); ++k) (void)pp.clock_voltage_table(static_cast<AtomPplibTableKind>(k), &t);
    static AtomCacLeakageTable cac;
    (void)pp.cac_leakage_table(&cac);
  }
}

void test_bit_flips() {
  Body igp(512);
  igp.u16(0x11C, 77);
  Opened base;
  CHECK(open_image({{data::kGFX_Info, Body(24).bytes, 2, 3},
                    {data::kASIC_InternalSS_Info, ss_entries({{10000, 50, 3000, 4, 0x1}, {50000, 25, 3000, 2, 0x10}}), 3, 1},
                    {data::kIntegratedSystemInfo, igp.bytes, 1, 7},
                    {data::kPPLL_SS_Info, ppll_entries({{0x10, 0, 0, 1, 2, 0xF1, 0, 2}}), 1, 1},
                    {data::kVoltageObjectInfo, voltage_objects_v3(), 3, 1},
                    {data::kVRAM_Info, mc_table(2, {{0, 5000, 0xA, 0xC}, {1, 6000, 0xB1, 0xB2}}), 2, 1},
                    {data::kASIC_ProfilingInfo, profiling_v21(), 2, 1},
                    {data::kPowerPlayInfo, pplib_v5(), 5, 1}},
                   false, base));
  read_everything(base.image);
  const uint32_t from = ImageBuilder::kMasterData;
  uint32_t opened = 0;
  for (uint64_t bit = uint64_t{from} * 8; bit < base.bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = base.bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage image;
    if (image.open(ConstByteView(flipped.data(), flipped.size())) != AtomError::None) continue;
    ++opened;
    read_everything(image);
  }
  CHECK(opened > 1000);
  // Every truncated image that still opens.
  for (size_t length = ImageBuilder::kFirstTable; length < base.bytes.size(); ++length) {
    std::vector<uint8_t> cut(base.bytes.begin(), base.bytes.begin() + static_cast<long>(length));
    AmdAtomImage image;
    if (image.open(ConstByteView(cut.data(), cut.size())) == AtomError::None) read_everything(image);
  }
  // A legacy PowerPlay table in place of the PPLib one, flipped too.
  Opened legacy;
  CHECK(open_image({{data::kPowerPlayInfo, powerplay(22, {mode(3, 0x8000 | 0x80, 0x20, 70000, 90000, 3, 9), mode(3, 0x4, 0, 1, 1, 0)}), 3, 1},
                    {data::kPowerPlayInfo, pplib_v6(), 6, 1}},
                   false, legacy));
  for (uint64_t bit = uint64_t{ImageBuilder::kFirstTable} * 8; bit < legacy.bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = legacy.bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage image;
    if (image.open(ConstByteView(flipped.data(), flipped.size())) == AtomError::None) read_everything(image);
  }
}

}  // namespace

int main() {
  test_gfx_info();
  test_multimedia_info();
  test_internal_ss();
  test_ppll_ss();
  test_ss_programming();
  test_voltage_objects();
  test_mc_register_table();
  test_profiling();
  test_legacy_powerplay();
  test_pplib_v5();
  test_pplib_v6();
  test_pplib_ext_tables();
  test_bit_flips();
  if (g_failed) {
    printf("AmdAtomPowerTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomPowerTablesTest: all passed\n");
  return 0;
}
