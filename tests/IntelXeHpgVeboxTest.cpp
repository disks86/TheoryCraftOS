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

// Host test of the VEBOX of docs/Hardware/Intel/XeHPG.VideoProgramming.md section 9 (IntelXeHpgVebox.cpp) and of the generated VEBOX
// tables (IntelXeHpgVeboxTables.hpp, from XeHPG.CommandsVebox.md): headers, field positions and default images worked out by hand from
// the document's tables, the IECP block layout, every builder with its refusals (nothing written), VEBOX_SURFACE_STATE by hand for
// planar, packed and RGB surfaces with every alignment rule, every dword of a DN + DI + IECP frame on DG2 and of a colour-conversion
// frame with the aux table and a fence on Meteor Lake, every job rule with nothing written, a writer too short at every length, and the
// status slot.
#include <stdio.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVebox.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

constexpr uint32_t kSdi = 0x10000002u;              // MI_STORE_DATA_IMM, 4 dwords
constexpr uint32_t kFlushDw = 0x13000002u;          // MI_FLUSH_DW, 4 dwords
constexpr uint32_t kGgtt = 1u << 22;
constexpr uint32_t kBbe = 0x05000000u;
constexpr uint32_t kSentinel = 0x5a5a5a5au;

// The command header of the VEBOX commands by hand: Command Type 3 (31:29), Pipeline 2 (28:27), opcode 4 (26:24), sub-opcode A
// (23:21), sub-opcode B (20:16), DWord Length = length - 2.
constexpr uint32_t vebox_header(uint32_t sub_b, uint32_t dwords) { return (3u << 29) | (2u << 27) | (4u << 24) | (sub_b << 16) | (dwords - 2); }

void test_generated_tables() {
  CHECK(vbx::vebox_state::kHeader == vebox_header(2, 19) && vbx::vebox_state::kHeader == 0x74020011u);
  CHECK(vbx::vebox_surface_state::kHeader == vebox_header(0, 9));
  CHECK(vbx::veb_di_iecp::kHeader == vebox_header(3, 25));
  CHECK(vbx::vebox_tiling_convert::kHeader == vebox_header(1, 5));
  // Field positions from the tables.
  const Field g = vbx::vebox_state::kGammaCorrectionValuesAddress;   // dwords 14-15, 63:12 of the qword
  CHECK(g.dword == 14 && g.lo == 12 && g.width == 52 && g.kind == FieldKind::InPlace);
  const Field p = vbx::vebox_state::kIecpStatePointerLow;
  CHECK(p.dword == 4 && p.lo == 12 && p.width == 20 && p.kind == FieldKind::InPlace);
  CHECK(vbx::vebox_state::kIecpStatePointerHigh.dword == 5 && vbx::vebox_state::kIecpStatePointerHigh.width == 16 &&
        vbx::vebox_state::kIecpStatePointerHigh.kind == FieldKind::Value);
  CHECK(vbx::vebox_surface_state::kSurfaceFormat.dword == 3 && vbx::vebox_surface_state::kSurfaceFormat.lo == 27 &&
        vbx::vebox_surface_state::kSurfaceFormat.width == 5);
  CHECK(vbx::veb_di_iecp::kSkinScoreOutputAddressHigh.dword == 23 && vbx::veb_di_iecp::kOutputStartingX.lo == 16);
  CHECK(vbx::vebox_dndi_state::kMaximumValue.dword == 47 && vbx::vebox_dndi_state::kMaximumValue.width == 32);
  CHECK(vbx::vebox_hdr_state::kToneMappingMaxValue.dword == 17442 && vbx::vebox_hdr_state::kDwords == 17443);
  // Named values.
  CHECK(vbx::vebox_surface_state::kSurfaceFormatPlanar4208 == 4 && vbx::vebox_surface_state::kSurfaceFormatB8G8R8A8Unorm == 17);
  CHECK(vbx::vebox_surface_state::kTileModeTilef == 3 && vbx::vebox_state::kDiOutputFramesOutputcurrentframeonly == 2);
  // The IECP block of 133 dwords and its order.
  namespace ie = vbx::vebox_iecp_state;
  CHECK(ie::kDwords == 133);
  CHECK(ie::kStdSteAt == 0 && ie::kAceLaceAt == 29 && ie::kTccAt == 60 && ie::kProcampAt == 71 && ie::kCscAt == 73 &&
        ie::kAlphaAoiAt == 85 && ie::kCcmAt == 88 && ie::kFrontEndCscAt == 103 && ie::kGamutControlAt == 115);
  CHECK(vbx::vebox_std_ste_state::kDwords == 29 && vbx::vebox_ace_lace_state::kDwords == 31 && vbx::vebox_tcc_state::kDwords == 11 &&
        vbx::vebox_procamp_state::kDwords == 2 && vbx::vebox_csc_state::kDwords == 12 && vbx::vebox_alpha_aoi_state::kDwords == 3 &&
        vbx::vebox_ccm_state::kDwords == 15 && vbx::vebox_front_end_csc_state::kDwords == 12 &&
        vbx::vebox_gamut_control_state::kDwords == 18);
  CHECK(vbx::vebox_dndi_state::kDwords == 53 && vbx::vebox_capture_pipe_state::kDwords == 7);
  CHECK(vbx::vebox_vertex_table::kDwords == 512);
  CHECK(vbx::gamut_expansion_gamma_correction::kEntries == 256 && vbx::gamut_expansion_gamma_correction::kDwords == 1024);
  CHECK(vbx::vebox_hdr_layout::kFwdGammaCorrectionAt == 16384 && vbx::vebox_hdr_layout::kToneMappingCorrectionEntries == 16 &&
        vbx::vebox_hdr_layout::kTrailerAt == 17440);
}

void test_default_images() {
  uint32_t tcc[11] = {};
  namespace t = vbx::vebox_tcc_state;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(t::kDefaults, t::kDefaultCount), t::kDwords, ArrayView<uint32_t>(tcc, 11)) ==
        XeHpgStatus::Ok);
  // Satfactor 220 (resolved), base colours 145 / 307 / 483, the slopes, colour bias 2 = 150 at 21:12, UV thresholds and max colour.
  CHECK(tcc[0] == ((220u << 8) | (220u << 16) | (220u << 24)));
  CHECK(tcc[1] == ((220u << 8) | (220u << 16) | (220u << 24)));
  CHECK(tcc[2] == (145u | (307u << 10) | (483u << 20)));
  CHECK(tcc[3] == (657u | (819u << 10) | (995u << 20)));
  CHECK(tcc[4] == (405u | (744u << 16)) && tcc[5] == (1131u | (407u << 16)) && tcc[6] == (372u | (377u << 16)));
  CHECK(tcc[7] == (150u << 12) && tcc[8] == 0);
  CHECK(tcc[9] == ((3u << 16) | (3u << 24)) && tcc[10] == (448u | (146u << 16)));
  uint32_t ste[29] = {};
  namespace s = vbx::vebox_std_ste_state;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(s::kDefaults, s::kDefaultCount), s::kDwords, ArrayView<uint32_t>(ste, 29)) ==
        XeHpgStatus::Ok);
  CHECK(ste[0] == ((31u << 4) | (14u << 10) | (110u << 16) | (154u << 24)));
  CHECK(ste[1] == (101u | (79u << 10) | (3u << 18) | (4u << 28)) && ste[1] == 0x400d3c65u);
  CHECK(ste[5] == (20u << 16));                                   // InvSkinTypesMargin resolved to 20
  CHECK(ste[12] == (200u | (200u << 8) | (256u << 16)));          // B2U 200, B3U 200 (resolved), S0U 256
  CHECK(ste[18] == (256u | (122u << 11) | (6u << 18) | (14u << 25)));
  CHECK(ste[27] == (299u | (256u << 11)));                        // Hues0Dark resolved to 299
  uint32_t dn[53];
  namespace d = vbx::vebox_dndi_state;
  for (uint32_t& v : dn) v = kSentinel;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(d::kDefaults, d::kDefaultCount), d::kDwords, ArrayView<uint32_t>(dn, 53)) ==
        XeHpgStatus::Ok);
  CHECK(dn[0] == 0 && dn[1] == (8u << 28) && dn[2] == (32u << 5));
  CHECK(dn[3] == (1u << 11));                                     // TemporalGneEnable 1 as the document lists it
  CHECK(dn[6] == (80u << 1));
  CHECK(dn[47] == 0x3ffffffu);                                    // MaximumValue (resolved)
  CHECK(dn[44] == (32u | (64u << 8) | (128u << 16) | (255u << 24)));
  CHECK(dn[52] == 0);
  uint32_t pa[2] = {};
  namespace pr = vbx::vebox_procamp_state;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(pr::kDefaults, pr::kDefaultCount), pr::kDwords, ArrayView<uint32_t>(pa, 2)) ==
        XeHpgStatus::Ok);
  CHECK(pa[0] == (1u | (128u << 17)) && pa[1] == (256u << 16));
  uint32_t cap[7] = {};
  namespace c = vbx::vebox_capture_pipe_state;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(c::kDefaults, c::kDefaultCount), c::kDwords, ArrayView<uint32_t>(cap, 7)) ==
        XeHpgStatus::Ok);
  CHECK(cap[0] == (35u | (255u << 8) | (1u << 16) | (1u << 20) | (5u << 24) | (2u << 30)));
  CHECK(cap[1] == (10u | (10u << 4) | (175u << 8) | (100u << 16) | (10u << 24) | (10u << 28)));
  CHECK(cap[2] == ((64u << 8) | (253u << 16) | (230u << 24)) && cap[3] == 0 && cap[6] == 0);
  uint32_t gamut[18] = {};
  namespace gc = vbx::vebox_gamut_control_state;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(gc::kDefaults, gc::kDefaultCount), gc::kDwords, ArrayView<uint32_t>(gamut, 18)) ==
        XeHpgStatus::Ok);
  CHECK(gamut[0] == (18256u | (436u << 23)) && gamut[4] == 2096320u && gamut[7] == 2096960u);
  CHECK(gamut[15] == (287u | (164u << 10) | (205u << 20)));
  CHECK(gamut[16] == (820u | (3u << 28) | (1u << 31)));           // Compressionlineshift 3, Xvyccdecencenable 1 (resolved)
  // A wrong length writes nothing.
  uint32_t short_block[10];
  for (uint32_t& v : short_block) v = kSentinel;
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(t::kDefaults, t::kDefaultCount), t::kDwords, ArrayView<uint32_t>(short_block, 10)) ==
        XeHpgStatus::BadArgument);
  CHECK(short_block[0] == kSentinel && short_block[9] == kSentinel);
  CHECK(vebox_default_image(ArrayView<const vbx::FieldValue>(), 0, ArrayView<uint32_t>()) == XeHpgStatus::BadArgument);
}

void test_apply_fields() {
  namespace t = vbx::vebox_tcc_state;
  uint32_t tcc[11] = {};
  const vbx::FieldValue good[] = {{t::kTccEnable, 1}, {t::kBasecolor1, 1023}, {t::kInvUvmaxcolor, 0xffff}};
  CHECK(vebox_apply_fields(ArrayView<const vbx::FieldValue>(good, 3), ArrayView<uint32_t>(tcc, 11)) == XeHpgStatus::Ok);
  CHECK(tcc[0] == (1u << 7) && tcc[2] == 1023u && tcc[10] == 0xffff0000u);
  // A value one bit too wide, after a valid one: nothing written.
  const vbx::FieldValue wide[] = {{t::kSatfactor1, 5}, {t::kBasecolor2, 1024}};
  CHECK(vebox_apply_fields(ArrayView<const vbx::FieldValue>(wide, 2), ArrayView<uint32_t>(tcc, 11)) == XeHpgStatus::BadArgument);
  CHECK(tcc[0] == (1u << 7) && tcc[2] == 1023u);
  // A field outside the block (a TCC field applied to the 2-dword ProcAmp block).
  uint32_t pa[2] = {7, 9};
  const vbx::FieldValue outside[] = {{t::kColorbias1, 1}};
  CHECK(vebox_apply_fields(ArrayView<const vbx::FieldValue>(outside, 1), ArrayView<uint32_t>(pa, 2)) == XeHpgStatus::BadArgument);
  CHECK(pa[0] == 7 && pa[1] == 9);
  // An InPlace field takes the address bits: low bits must be zero.
  uint32_t st[19] = {};
  const vbx::FieldValue misaligned[] = {{vbx::vebox_state::kDnDiStatePointerLow, 0x1000u | 0x10u}};
  CHECK(vebox_apply_fields(ArrayView<const vbx::FieldValue>(misaligned, 1), ArrayView<uint32_t>(st, 19)) == XeHpgStatus::BadArgument);
  const vbx::FieldValue aligned[] = {{vbx::vebox_state::kDnDiStatePointerLow, 0xabcde000u}};
  CHECK(vebox_apply_fields(ArrayView<const vbx::FieldValue>(aligned, 1), ArrayView<uint32_t>(st, 19)) == XeHpgStatus::Ok && st[2] == 0xabcde000u);
  // Wider than a dword (the qword gamma address) is not a state field.
  const vbx::FieldValue qword[] = {{vbx::vebox_state::kGammaCorrectionValuesAddress, 0x1000}};
  CHECK(vebox_apply_fields(ArrayView<const vbx::FieldValue>(qword, 1), ArrayView<uint32_t>(st, 19)) == XeHpgStatus::BadArgument);
}

void test_dndi() {
  uint32_t dn[53] = {};
  VeboxDndiParams p;
  CHECK(build_vebox_dndi_state(p, ArrayView<uint32_t>(dn, 53)) == XeHpgStatus::Ok);
  CHECK(dn[3] == ((1u << 11) | (1u << 10)));                     // progressive DN with the documented temporal GNE
  CHECK(dn[38] == (1u << 3));                                     // top field first
  CHECK(dn[6] == (80u << 1));
  p.chroma_denoise = true;
  p.progressive = false;
  p.top_field_first = false;
  p.motion_compensated = true;
  CHECK(build_vebox_dndi_state(p, ArrayView<uint32_t>(dn, 53)) == XeHpgStatus::Ok);
  CHECK(dn[3] == (1u << 11) && dn[38] == (1u << 7) && dn[6] == ((80u << 1) | 1u));
  uint32_t small[52];
  for (uint32_t& v : small) v = kSentinel;
  CHECK(build_vebox_dndi_state(p, ArrayView<uint32_t>(small, 52)) == XeHpgStatus::BadArgument);
  CHECK(small[0] == kSentinel);
}

void test_iecp() {
  uint32_t st[133];
  VeboxIecpParams p;
  CHECK(build_vebox_iecp_state(p, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::Ok);
  // Defaults with every block off: STD/STE dword 0 without its enables, ProcAmp's default enable cleared, CSC identity off.
  CHECK(st[0] == ((31u << 4) | (14u << 10) | (110u << 16) | (154u << 24)));
  CHECK(st[29] == (26u << 2));                                    // ACE off, skin threshold 26
  CHECK(st[60] == ((220u << 8) | (220u << 16) | (220u << 24)));   // TCC off
  CHECK(st[71] == (128u << 17) && st[72] == (256u << 16));
  CHECK(st[73] == 65536u && st[77] == 65536u && st[81] == 65536u && st[74] == 0);
  CHECK(st[85] == 0 && st[86] == 0 && st[87] == 0);
  CHECK(st[88] == 18256u && st[89] == 44672u && st[92] == 33553600u);   // CCM defaults, enable bit 31 clear
  CHECK(st[103] == 65536u && st[107] == 65536u && st[111] == 65536u);
  CHECK(st[115] == (18256u | (436u << 23)) && st[131] == (820u | (3u << 28) | (1u << 31)) && st[132] == 0);

  p.std_ste = true;
  p.tcc = true;
  p.ace = true;
  p.procamp.enable = true;
  p.procamp.brightness = -16;        // -1.0 in s7.4
  p.procamp.contrast = 160;          // 1.25
  p.procamp.sin_cs = -50;
  p.procamp.cos_cs = 200;
  p.csc.enable = true;
  const int32_t bt601[9] = {76284, 0, 104595, 76284, -25690, -53281, 76284, 132186, 0};
  for (uint32_t i = 0; i < 9; ++i) p.csc.c[i] = bt601[i];
  p.csc.offset_in[0] = 0xfff0;
  p.csc.offset_in[1] = 0xff80;
  p.csc.offset_in[2] = 0xff80;
  p.csc.offset_out[2] = 7;
  p.front_end_csc.enable = true;
  p.front_end_csc.c[1] = -1;
  p.front_end_csc.offset_out[0] = 0x1234;
  p.alpha_from_state = true;
  p.alpha = 0xbeef;
  CHECK(build_vebox_iecp_state(p, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::Ok);
  CHECK(st[0] == (3u | (31u << 4) | (14u << 10) | (110u << 16) | (154u << 24)));
  CHECK(st[29] == ((26u << 2) | 1u));
  CHECK(st[60] == ((1u << 7) | (220u << 8) | (220u << 16) | (220u << 24)));
  CHECK(st[71] == (1u | (0xff0u << 1) | (160u << 17)));
  CHECK(st[72] == (0xffceu | (200u << 16)));
  CHECK(st[73] == (76284u | (1u << 31)) && st[74] == 0 && st[75] == 104595u);
  CHECK(st[77] == ((0u - 25690u) & 0x7ffffu) && st[78] == ((0u - 53281u) & 0x7ffffu) && st[80] == 132186u);
  CHECK(st[82] == (0xfff0u) && st[83] == 0xff80u && st[84] == (0xff80u | (7u << 16)));
  CHECK(st[103] == (65536u | (1u << 31)) && st[104] == 0x7ffffu && st[112] == (0x1234u << 16));
  CHECK(st[85] == (0xbeefu | (1u << 16)));

  // Refusals: out of range in each kind of field; nothing written.
  uint32_t before[133];
  memcpy(before, st, sizeof(st));
  VeboxIecpParams bad = p;
  bad.procamp.brightness = 2048;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  bad = p;
  bad.procamp.brightness = -2049;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  bad = p;
  bad.procamp.contrast = 2048;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  bad = p;
  bad.procamp.cos_cs = 32768;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  bad = p;
  bad.procamp.sin_cs = -32769;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  bad = p;
  bad.csc.c[4] = 1 << 18;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  bad = p;
  bad.front_end_csc.c[8] = -(1 << 18) - 1;
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::BadArgument);
  CHECK(memcmp(before, st, sizeof(st)) == 0);
  // The limits themselves are taken.
  bad = p;
  bad.procamp.brightness = -2048;
  bad.csc.c[0] = (1 << 18) - 1;
  bad.front_end_csc.c[0] = -(1 << 18);
  CHECK(build_vebox_iecp_state(bad, ArrayView<uint32_t>(st, 133)) == XeHpgStatus::Ok);
  CHECK(st[71] == (1u | (0x800u << 1) | (160u << 17)) && st[73] == (0x3ffffu | (1u << 31)) && st[103] == (0x40000u | (1u << 31)));
  uint32_t small[115];
  for (uint32_t& v : small) v = kSentinel;
  CHECK(build_vebox_iecp_state(p, ArrayView<uint32_t>(small, 115)) == XeHpgStatus::BadArgument);   // the 115-dword reading (19 Open gaps)
  CHECK(small[0] == kSentinel);
}

void test_gamma() {
  static uint32_t table[1024];
  CHECK(build_vebox_gamma_identity(ArrayView<uint32_t>(table, 1024)) == XeHpgStatus::Ok);
  for (uint32_t d = 0; d < 4; ++d) CHECK(table[d] == 0);
  for (uint32_t d = 4; d < 8; ++d) CHECK(table[d] == (256u | (256u << 16)));
  for (uint32_t d = 4 * 100; d < 4 * 101; ++d) CHECK(table[d] == (25600u | (25600u << 16)));
  for (uint32_t d = 4 * 254; d < 4 * 255; ++d) CHECK(table[d] == (65024u | (65024u << 16)));
  for (uint32_t d = 4 * 255; d < 1024; ++d) CHECK(table[d] == 0xffffffffu);
  uint32_t small[1020];
  small[0] = kSentinel;
  CHECK(build_vebox_gamma_identity(ArrayView<uint32_t>(small, 1020)) == XeHpgStatus::BadArgument && small[0] == kSentinel);
}

VeboxSurface nv12_1080p() {
  VeboxSurface s;
  s.format = VeboxFormat::Nv12;
  s.width = 1920;
  s.height = 1080;
  s.pitch = 1920;
  s.chroma_row = 1088;
  return s;
}

void test_surface_state() {
  uint32_t dw[9] = {};
  VeboxSurface s = nv12_1080p();
  CHECK(vebox_surface_state(s, false, true, ArrayView<uint32_t>(dw, 9)) == XeHpgStatus::Ok);
  CHECK(dw[0] == 0x74000007u && dw[1] == 0);
  CHECK(dw[2] == ((1919u << 4) | (1079u << 18)));
  CHECK(dw[3] == ((1919u << 3) | (1u << 20) | (4u << 27)));
  CHECK(dw[4] == 1088u && dw[5] == 0 && dw[6] == 0 && dw[7] == 1919u && dw[8] == 0);
  // Output YUY2, Tile4 with a frame offset and a compression format.
  VeboxSurface y = s;
  y.format = VeboxFormat::Yuy2;
  y.tiling = VeboxTiling::Tile4;
  y.pitch = 3840;
  y.chroma_row = 0;
  y.frame_row = 8;
  y.compression_format = 3;
  CHECK(vebox_surface_state(y, true, false, ArrayView<uint32_t>(dw, 9)) == XeHpgStatus::Ok);
  CHECK(dw[1] == 1u && dw[3] == (3u | (3839u << 3) | (0u << 27)) && dw[4] == 0 && dw[6] == 8u && dw[7] == (3839u | (3u << 27)));
  // RGB formats and their SurfaceFormat values.
  struct Case {
    VeboxFormat format;
    uint32_t bpp, value;
  };
  const Case cases[] = {{VeboxFormat::Rgba8, 4, 8}, {VeboxFormat::Bgra8, 4, 17}, {VeboxFormat::Rgb10a2, 4, 7}, {VeboxFormat::Rgba16, 8, 13},
                        {VeboxFormat::Ayuv, 4, 5},  {VeboxFormat::Y410, 4, 16},  {VeboxFormat::Y416, 8, 9},    {VeboxFormat::Y210, 4, 6},
                        {VeboxFormat::Y216, 4, 6},  {VeboxFormat::Uyvy, 2, 3},   {VeboxFormat::Yvyu, 2, 2},    {VeboxFormat::Vyuy, 2, 1},
                        {VeboxFormat::Y8, 1, 11},   {VeboxFormat::Y16, 2, 15}};
  for (const Case& c : cases) {
    VeboxSurface r;
    r.format = c.format;
    r.width = 640;
    r.height = 480;
    r.pitch = 640 * c.bpp;
    CHECK(vebox_surface_state(r, true, false, ArrayView<uint32_t>(dw, 9)) == XeHpgStatus::Ok);
    CHECK((dw[3] >> 27) == c.value && ((dw[3] >> 20) & 1) == 0);
    r.pitch -= 64;   // one cache line short of a row
    CHECK(vebox_surface_state(r, true, false, ArrayView<uint32_t>(dw, 9)) == XeHpgStatus::BadArgument);
  }
  // P010 interleaved, P216 planar without interleave.
  VeboxSurface p = s;
  p.format = VeboxFormat::P010;
  p.pitch = 3840;
  CHECK(vebox_surface_state(p, false, false, ArrayView<uint32_t>(dw, 9)) == XeHpgStatus::Ok && (dw[3] >> 27) == 12u && ((dw[3] >> 20) & 1) == 1);
  p.format = VeboxFormat::P216;
  CHECK(vebox_surface_state(p, false, false, ArrayView<uint32_t>(dw, 9)) == XeHpgStatus::Ok && (dw[3] >> 27) == 10u && ((dw[3] >> 20) & 1) == 0);

  // Refusals, nothing written.
  auto refused = [&](const VeboxSurface& r, bool di) {
    uint32_t out[9];
    for (uint32_t& v : out) v = kSentinel;
    const bool bad = vebox_surface_state(r, false, di, ArrayView<uint32_t>(out, 9)) == XeHpgStatus::BadArgument;
    return bad && out[0] == kSentinel && out[8] == kSentinel;
  };
  VeboxSurface r = s;
  r.width = 1919;
  CHECK(refused(r, false));                         // NV12 odd width
  r = s;
  r.height = 1081;
  CHECK(refused(r, false));
  r = s;
  r.height = 1082;
  r.chroma_row = 1088;
  CHECK(!refused(r, false) && refused(r, true));    // even, but not a multiple of 4 with DI
  r = y;
  r.height = 1081;
  CHECK(!refused(r, false) && refused(r, true));    // packed 4:2:2: even height only with DI
  r = s;
  r.pitch = 1920 + 32;
  CHECK(refused(r, false));                         // linear pitch not a multiple of 64
  r = y;
  r.pitch = 3840 + 64;
  CHECK(refused(r, false));                         // Tile4 pitch not a multiple of 128
  r = s;
  r.chroma_row = 1079;
  CHECK(refused(r, false));                         // chroma inside the luma plane
  r.chroma_row = 1u << 15;
  CHECK(refused(r, false));
  r = y;
  r.chroma_row = 1088;
  CHECK(refused(r, false));                         // a chroma row for a packed format
  r = s;
  r.width = 16386;
  r.pitch = 16448;
  CHECK(refused(r, false));
  r = s;
  r.width = 0;
  CHECK(refused(r, false));
  r = s;
  r.pitch = 1u << 17;
  CHECK(!refused(r, false));                        // the largest pitch
  r.pitch = (1u << 17) + 64;
  CHECK(refused(r, false));
  r = s;
  r.frame_row = 1u << 15;
  CHECK(refused(r, false));
  r = s;
  r.compression_format = 32;
  CHECK(refused(r, false));
  r = s;
  r.format = static_cast<VeboxFormat>(200);
  CHECK(refused(r, false));
  r = s;
  r.tiling = static_cast<VeboxTiling>(4);
  CHECK(refused(r, false));
  uint32_t eight[8];
  CHECK(vebox_surface_state(s, false, false, ArrayView<uint32_t>(eight, 8)) == XeHpgStatus::BadArgument);
}

VeboxBuffer buf(uint64_t address, uint8_t mocs = 2) {
  VeboxBuffer b;
  b.address = address;
  b.mocs = mocs;
  return b;
}

// DN + DI + IECP on an interlaced NV12 frame, not the first.
VeboxJob full_job() {
  VeboxJob j;
  j.denoise = true;
  j.deinterlace = true;
  j.iecp = true;
  j.state_mocs = 3;
  j.dndi_state = 0x1'0000'1000ull;
  j.iecp_state = 0x2000;
  j.vertex_table = 0x3000;
  j.capture_pipe_state = 0x4000;
  j.input = nv12_1080p();
  j.output = nv12_1080p();
  j.current_input = buf(0x10'0000);
  j.previous_input = buf(0x20'0000);
  j.stmm_input = buf(0x30'0000);
  j.stmm_output = buf(0x40'0000);
  j.denoised_output = buf(0x50'0000);
  j.current_output = buf(0xab'cdef'1000ull, 5);
  j.current_output.compressed = true;
  j.current_output.render_compression = true;
  j.current_output.priority = 3;
  j.previous_output = buf(0x70'0000);
  j.statistics = buf(0x80'0000, 0);
  return j;
}

void test_dg2_frame() {
  const XeHpgIdentity id = dg2();
  uint32_t space[128] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
  VeboxFrameSetup s;
  s.instance = 1;
  s.status_slot = 0x1'2345'6780ull;
  s.status_ggtt = true;
  s.submission = 9;
  const VeboxJob j = full_job();
  CHECK(vebox_frame_dwords(id, s) == 79);
  CHECK(emit_vebox_frame(id, w, s, j) == XeHpgStatus::Ok);
  CHECK(w.count() == 79);
  uint32_t i = 0;
  CHECK(space[i++] == (kSdi | kGgtt) && space[i++] == 0x23456780u && space[i++] == 1u && space[i++] == 10u);
  // VEBOX_STATE.
  CHECK(space[i++] == 0x74020011u);
  CHECK(space[i++] == ((1u << 2) | (1u << 3) | (1u << 4) | (6u << 25)));   // IECP, DN, DI; state MOCS 3 << 1 at 31:25
  CHECK(space[i++] == 0x1000u && space[i++] == 1u);                      // DN/DI state
  CHECK(space[i++] == 0x2000u && space[i++] == 0u);                      // IECP state
  CHECK(space[i++] == 0u && space[i++] == 0u);                           // no gamut / HDR state
  CHECK(space[i++] == 0x3000u && space[i++] == 0u);
  CHECK(space[i++] == 0x4000u && space[i++] == 0u);
  for (uint32_t k = 12; k <= 18; ++k) CHECK(space[i++] == 0u);
  // The two surfaces: input (identification 0) and output (1).
  CHECK(space[i++] == 0x74000007u && space[i++] == 0u && space[i++] == ((1919u << 4) | (1079u << 18)));
  CHECK(space[i++] == ((1919u << 3) | (1u << 20) | (4u << 27)) && space[i++] == 1088u);
  i += 4;
  CHECK(space[i++] == 0x74000007u && space[i++] == 1u);
  i += 7;
  // VEB_DI_IECP: the whole width, then each surface's two dwords.
  CHECK(space[i++] == 0x74030017u);
  CHECK(space[i++] == 1919u);
  CHECK(space[i++] == (0x100000u | (2u << 1)) && space[i++] == 0u);      // current input
  CHECK(space[i++] == (0x200000u | (2u << 1)) && space[i++] == 0u);      // previous input
  CHECK(space[i++] == (0x300000u | (2u << 1)) && space[i++] == 0u);      // STMM in
  CHECK(space[i++] == (0x400000u | (2u << 1)) && space[i++] == 0u);      // STMM out
  CHECK(space[i++] == (0x500000u | (2u << 1)) && space[i++] == 0u);      // denoised
  CHECK(space[i++] == (0xcdef1000u | (5u << 1) | (1u << 7) | (1u << 8)) && space[i++] == (0xabu | (3u << 30)));   // current output
  CHECK(space[i++] == (0x700000u | (2u << 1)) && space[i++] == 0u);      // previous output
  CHECK(space[i++] == 0x800000u && space[i++] == 0u);                    // statistics, MOCS 0
  for (uint32_t k = 18; k <= 24; ++k) CHECK(space[i++] == 0u);           // alpha / vignette, histogram, skin score, output range
  // MI_FLUSH_DW, MI_FLUSH_DW, the end tag, MI_BATCH_BUFFER_END.
  CHECK(space[i++] == kFlushDw);
  i += 3;
  CHECK(space[i++] == kFlushDw);
  i += 3;
  CHECK(space[i++] == (kSdi | kGgtt) && space[i++] == 0x23456780u + 60 && space[i++] == 1u && space[i++] == 10u);
  CHECK(space[i++] == kBbe);
  CHECK(i == 79);
}

void test_mtl_frame() {
  const XeHpgIdentity id = mtl();
  uint32_t space[128] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
  VeboxFrameSetup s;
  s.instance = 0;
  s.status_slot = 0x4000;
  s.submission = 0;
  s.aux_table_root = 0x12'3456'8000ull;
  s.fence_address = 0x9000'0008ull;
  s.fence_value = 77;
  // Colour conversion only: NV12 in, BGRA out, through the IECP CSC, with gamut compression.
  VeboxJob j;
  j.iecp = true;
  j.gamut_compression = true;
  j.gamut_expansion = true;
  j.gamut_expansion_front = true;
  j.iecp_state = 0x7000;
  j.gamut_state = 0x8000;
  j.input = nv12_1080p();
  j.output.format = VeboxFormat::Bgra8;
  j.output.width = 1920;
  j.output.height = 1080;
  j.output.pitch = 7680;
  j.current_input = buf(0x10'0000);
  j.current_output = buf(0x20'0000);
  j.ace_histogram = buf(0x30'0000, 1);
  CHECK(vebox_frame_dwords(id, s) == 84);
  CHECK(emit_vebox_frame(id, w, s, j) == XeHpgStatus::Ok);
  CHECK(w.count() == 84);
  uint32_t i = 0;
  // The VEBOX 0 aux-table pair (9.9).
  CHECK(space[i++] == 0x11000003u);
  CHECK(space[i++] == 0x4230u && space[i++] == 0x34568000u && space[i++] == 0x4234u && space[i++] == 0x12u);
  CHECK(space[i++] == kSdi && space[i++] == 0x4000u && space[i++] == 0u && space[i++] == 1u);
  CHECK(space[i++] == 0x74020011u);
  CHECK(space[i++] == (1u | 2u | 4u | (1u << 22)));
  CHECK(space[i++] == 0u && space[i++] == 0u);                           // no DN/DI state
  CHECK(space[i++] == 0x7000u && space[i++] == 0u);
  CHECK(space[i++] == 0x8000u && space[i++] == 0u);
  i += 11;
  i += 9;                                                                 // input surface
  CHECK(space[i++] == 0x74000007u && space[i++] == 1u && space[i++] == ((1919u << 4) | (1079u << 18)));
  CHECK(space[i++] == ((7679u << 3) | (17u << 27)));
  i += 5;
  CHECK(space[i++] == 0x74030017u && space[i++] == 1919u);
  CHECK(space[i++] == (0x100000u | 4u) && space[i++] == 0u);
  for (uint32_t k = 4; k <= 11; ++k) CHECK(space[i++] == 0u);
  CHECK(space[i++] == (0x200000u | 4u) && space[i++] == 0u);             // current output
  for (uint32_t k = 14; k <= 19; ++k) CHECK(space[i++] == 0u);
  CHECK(space[i++] == (0x300000u | 2u) && space[i++] == 0u);             // ACE histogram
  for (uint32_t k = 22; k <= 24; ++k) CHECK(space[i++] == 0u);
  // The fence on the first MI_FLUSH_DW (PPGTT: no GTT bit).
  CHECK(space[i++] == (kFlushDw | 0x4000u) && space[i++] == 0x90000008u && space[i++] == 0u && space[i++] == 77u);
  CHECK(space[i++] == kFlushDw);
  i += 3;
  CHECK(space[i++] == kSdi && space[i++] == 0x4000u + 60 && space[i++] == 0u && space[i++] == 1u);
  CHECK(space[i++] == kBbe && i == 84);
}

void test_job_rules() {
  const XeHpgIdentity d = dg2(), m = mtl();
  VeboxFrameSetup s;
  s.status_slot = 0x4000;
  auto refused = [&](const XeHpgIdentity& id, const VeboxFrameSetup& setup, const VeboxJob& job, XeHpgStatus want) {
    uint32_t space[128];
    for (uint32_t& v : space) v = kSentinel;
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
    const bool got = emit_vebox_frame(id, w, setup, job) == want;
    return got && w.count() == 0 && w.ok() && space[0] == kSentinel;
  };
  const VeboxJob ok = full_job();
  {
    uint32_t space[128];
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
    CHECK(emit_vebox_frame(d, w, s, ok) == XeHpgStatus::Ok);
  }
  CHECK(refused(XeHpgIdentity{}, s, ok, XeHpgStatus::NotReady));
  VeboxFrameSetup bs = s;
  bs.instance = 4;
  CHECK(refused(d, bs, ok, XeHpgStatus::BadArgument));
  bs = s;
  bs.status_slot = 0;
  CHECK(refused(d, bs, ok, XeHpgStatus::BadArgument));
  bs.status_slot = 0x4020;
  CHECK(refused(d, bs, ok, XeHpgStatus::BadArgument));
  bs.status_slot = (1ull << 48) - 32;
  CHECK(refused(d, bs, ok, XeHpgStatus::BadArgument));
  bs = s;
  bs.fence_address = 0x1004;
  CHECK(refused(d, bs, ok, XeHpgStatus::BadArgument));
  bs = s;
  bs.aux_table_root = 0x8000;
  CHECK(refused(d, bs, ok, XeHpgStatus::Unsupported));   // DG2 has flat CCS
  bs.aux_table_root = 0x8100;
  CHECK(refused(m, bs, ok, XeHpgStatus::BadArgument));

  struct Rule {
    void (*change)(VeboxJob&);
  };
  const Rule rules[] = {
      {[](VeboxJob& j) { j.dndi_state = 0; }},
      {[](VeboxJob& j) { j.dndi_state = 0x1100; }},
      {[](VeboxJob& j) { j.iecp_state = 0; }},
      {[](VeboxJob& j) { j.iecp_state = 1ull << 48; }},
      {[](VeboxJob& j) { j.vertex_table = 0x3008; }},
      {[](VeboxJob& j) { j.capture_pipe_state = 0x10; }},
      {[](VeboxJob& j) { j.gamut_expansion = true; }},                   // no gamut state
      {[](VeboxJob& j) { j.gamut_expansion_front = true; }},             // the position without expansion
      {[](VeboxJob& j) { j.state_mocs = 64; }},
      {[](VeboxJob& j) { j.current_input = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.previous_input = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.stmm_input = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.stmm_output = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.denoised_output = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.current_output = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.previous_output = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.statistics = VeboxBuffer{}; }},
      {[](VeboxJob& j) { j.current_input.address = 0x10'0800; }},
      {[](VeboxJob& j) { j.previous_input.address = 1ull << 48; }},
      {[](VeboxJob& j) { j.stmm_input.mocs = 64; }},
      {[](VeboxJob& j) { j.statistics.priority = 4; }},
      {[](VeboxJob& j) { j.previous_output.render_compression = true; }},   // a compression type without compression
      {[](VeboxJob& j) { j.ace_histogram.mocs = 1; }},                       // control bits on an unused surface
      {[](VeboxJob& j) { j.di_output = static_cast<VeboxDiOutput>(3); }},
      {[](VeboxJob& j) { j.output.width = 1280; j.output.pitch = 1280; }},   // no scaling without the SFC
      {[](VeboxJob& j) { j.input.height = 1082; j.output.height = 1082; }},                           // DI needs a multiple of 4
      {[](VeboxJob& j) { j.output.pitch = 100; }},
      {[](VeboxJob& j) { j.denoise = false; j.deinterlace = false; j.first_frame = true; }},
      {[](VeboxJob& j) { j.deinterlace = false; j.di_output = VeboxDiOutput::CurrentOnly; }},
      {[](VeboxJob& j) { j.denoise = false; j.disable_temporal_denoise = true; }},
  };
  for (const Rule& r : rules) {
    VeboxJob j = full_job();
    r.change(j);
    CHECK(refused(d, s, j, XeHpgStatus::BadArgument));
  }
  // What each function does not need may be left out.
  VeboxJob j = full_job();
  j.first_frame = true;
  j.previous_input = VeboxBuffer{};
  j.di_output = VeboxDiOutput::CurrentOnly;
  j.previous_output = VeboxBuffer{};
  {
    uint32_t space[128];
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
    CHECK(emit_vebox_frame(d, w, s, j) == XeHpgStatus::Ok);
    CHECK((space[5] & 0x3f8u) == ((1u << 3) | (1u << 4) | (1u << 5) | (2u << 8)));   // DN, DI, first frame, current only
  }
  // DN alone writes only the denoised frame: no current output, no IECP or DI surfaces.
  VeboxJob dn;
  dn.denoise = true;
  dn.disable_temporal_denoise = true;
  dn.dndi_state = 0x1000;
  dn.input = nv12_1080p();
  dn.output = nv12_1080p();
  dn.current_input = buf(0x10'0000);
  dn.previous_input = buf(0x20'0000);
  dn.denoised_output = buf(0x30'0000);
  dn.statistics = buf(0x40'0000);
  {
    uint32_t space[128];
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
    CHECK(emit_vebox_frame(d, w, s, dn) == XeHpgStatus::Ok);
    CHECK(space[5] == ((1u << 3) | (1u << 18)));
  }
  dn.first_frame = false;
  dn.previous_input = VeboxBuffer{};
  CHECK(refused(d, s, dn, XeHpgStatus::BadArgument));
}

void test_short_writer() {
  const XeHpgIdentity m = mtl();
  VeboxFrameSetup s;
  s.status_slot = 0x4000;
  s.aux_table_root = 0x8000;
  VeboxJob j = full_job();
  const uint32_t total = vebox_frame_dwords(m, s);
  CHECK(total == 84);
  for (uint32_t n = 0; n < total; ++n) {
    uint32_t space[128];
    for (uint32_t& v : space) v = kSentinel;
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, n));
    CHECK(emit_vebox_frame(m, w, s, j) == XeHpgStatus::NoSpace);
    CHECK(w.count() == 0 && w.ok() && space[0] == kSentinel);
  }
  uint32_t space[84];
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 84));
  CHECK(emit_vebox_frame(m, w, s, j) == XeHpgStatus::Ok && w.count() == 84);
  // A writer that already holds commands: the frame follows them.
  uint32_t more[100];
  IntelMemCommandWriter w2(ArrayView<uint32_t>(more, 100));
  CHECK(w2.emit(0u));
  CHECK(emit_vebox_frame(m, w2, s, j) == XeHpgStatus::Ok && w2.count() == 85 && more[1] == 0x11000003u);
}

void put_le(uint8_t* bytes, uint32_t dword, uint32_t value) {
  for (uint32_t b = 0; b < 4; ++b) bytes[dword * 4 + b] = static_cast<uint8_t>(value >> (8 * b));
}

void test_status() {
  VeboxFrameSetup s;
  s.submission = 41;
  uint8_t slot[64] = {};
  bool done = true;
  CHECK(read_vebox_status(s, ConstByteView(slot, 64), &done) == XeHpgStatus::Ok && !done);
  put_le(slot, 0, 42);
  CHECK(read_vebox_status(s, ConstByteView(slot, 64), &done) == XeHpgStatus::Ok && !done);   // started, not ended
  put_le(slot, 15, 42);
  CHECK(read_vebox_status(s, ConstByteView(slot, 64), &done) == XeHpgStatus::Ok && done);
  put_le(slot, 0, 43);
  CHECK(read_vebox_status(s, ConstByteView(slot, 64), &done) == XeHpgStatus::Ok && !done);   // another submission's start
  memset(slot, 0xff, sizeof(slot));
  CHECK(read_vebox_status(s, ConstByteView(slot, 64), &done) == XeHpgStatus::Dead);
  s.submission = 0xfffffffeu;   // a tag of all-ones is a real tag
  CHECK(read_vebox_status(s, ConstByteView(slot, 64), &done) == XeHpgStatus::Ok && done);
  CHECK(read_vebox_status(s, ConstByteView(slot, 60), &done) == XeHpgStatus::BadArgument);
  // Every single-bit flip of a finished slot's tags reads as not finished.
  s.submission = 41;
  uint8_t good[64] = {};
  put_le(good, 0, 42);
  put_le(good, 15, 42);
  for (uint32_t bit = 0; bit < 64 * 8; ++bit) {
    uint8_t flipped[64];
    memcpy(flipped, good, 64);
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t dword = bit / 32;
    CHECK(read_vebox_status(s, ConstByteView(flipped, 64), &done) == XeHpgStatus::Ok);
    CHECK(done == (dword != 0 && dword != 15));
  }
}

}  // namespace

int main() {
  test_generated_tables();
  test_default_images();
  test_apply_fields();
  test_dndi();
  test_iecp();
  test_gamma();
  test_surface_state();
  test_dg2_frame();
  test_mtl_frame();
  test_job_rules();
  test_short_writer();
  test_status();
  if (g_failed != 0) {
    printf("IntelXeHpgVeboxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVeboxTest: all passed\n");
  return 0;
}
