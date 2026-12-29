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

// IntelGen7Vebox against the Video companion sections 8 and 9: the exact dwords of the three commands and every rejection; the
// DN/DI table (each field of section 9 placed at its bits reassembles the generated defaults; the per-frame bits); the IECP table
// blocks at their byte offsets, the curve choice, the ProcAmp and CSC encodings and their range checks; the CSC choice; the
// stream's deinterlacing sequence (first frame, second field, STMM swap, output slot and select, field order) and its failure
// paths, which leave the batch, the pages and the stream untouched; and section 19's test: an NV12 (and YUY2) to RGBA pass run on
// the VEBOX model (tests/FakeIntelGen7Vebox.hpp) matches the BT.601 formula within rounding.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "FakeIntelGen7Vebox.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vebox.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBase = 0x01000000;
constexpr uint32_t kMemory = 8u << 20;
constexpr uint32_t kDndi = kBase, kIecp = kBase + 0x1000, kGamut = kBase + 0x2000, kVertex = kBase + 0x3000;
constexpr uint32_t kStmm0 = kBase + 0x10000, kStmm1 = kBase + 0x20000, kStats = kBase + 0x30000;
constexpr uint32_t kDnScratch = kBase + 0x40000, kCurScratch = kBase + 0x50000, kPrevScratch = kBase + 0x60000;
constexpr uint32_t kInput = kBase + 0x100000, kInput2 = kBase + 0x180000, kOutput = kBase + 0x200000;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

VeboxSurface nv12(uint32_t address, uint32_t w, uint32_t h) {
  VeboxSurface s;
  s.address = address;
  s.width = w;
  s.height = h;
  s.pitch = (w + 63u) & ~63u;
  s.format = VeboxFormat::Nv12;
  s.chroma_row = (h + 1u) & ~1u;
  return s;
}

VeboxSurface rgba(uint32_t address, uint32_t w, uint32_t h) {
  VeboxSurface s;
  s.address = address;
  s.width = w;
  s.height = h;
  s.pitch = w * 4;
  s.format = VeboxFormat::Rgba;
  return s;
}

VeboxScratch scratch() {
  VeboxScratch s;
  s.stmm[0] = kStmm0;
  s.stmm[1] = kStmm1;
  s.statistics = kStats;
  s.denoised = kDnScratch;
  s.current = kCurScratch;
  s.previous = kPrevScratch;
  return s;
}

VeboxTables tables() { return VeboxTables{kDndi, kIecp, kGamut, kVertex}; }

struct Pages {
  std::vector<uint32_t> dndi = std::vector<uint32_t>(veb::kTablePageDwords, 0xdeadbeef);
  std::vector<uint32_t> iecp = std::vector<uint32_t>(veb::kTablePageDwords, 0xdeadbeef);
  ArrayView<uint32_t> d() { return ArrayView<uint32_t>(dndi.data(), dndi.size()); }
  ArrayView<uint32_t> i() { return ArrayView<uint32_t>(iecp.data(), iecp.size()); }
};

struct Batch {
  std::vector<uint32_t> space = std::vector<uint32_t>(256, 0xffffffff);
  IntelMemCommandWriter w{ArrayView<uint32_t>(space.data(), space.size())};
};

void test_formats() {
  CHECK(vebox_format_code(VeboxFormat::Nv12) == 4);
  CHECK(vebox_format_code(VeboxFormat::Yuy2) == 0);
  CHECK(vebox_format_code(VeboxFormat::Ayuv) == 5);
  CHECK(vebox_format_code(VeboxFormat::Rgba) == 8);
  CHECK(vebox_format_is_yuv(VeboxFormat::Yuy2) && !vebox_format_is_yuv(VeboxFormat::Rgba));
  CHECK(vebox_bytes_per_pixel(VeboxFormat::Nv12) == 1 && vebox_bytes_per_pixel(VeboxFormat::Yuy2) == 2 &&
        vebox_bytes_per_pixel(VeboxFormat::Ayuv) == 4 && vebox_bytes_per_pixel(VeboxFormat::Rgba) == 4);
}

void test_commands() {
  {
    Batch b;
    VebStateFlags f;
    f.output_select = veb::kOutputBothFrames;
    f.first_frame = true;
    f.deinterlace = true;
    f.denoise = true;
    f.iecp = true;
    CHECK(veb_state(b.w, f, tables()) == MemStatus::Ok);
    CHECK(b.w.count() == 6);
    CHECK(b.space[0] == 0x74020004u);
    CHECK(b.space[1] == ((1u << 7) | (1u << 6) | (1u << 5) | (1u << 4) | (1u << 3) | (1u << 2)));
    CHECK(b.space[2] == kDndi && b.space[3] == kIecp && b.space[4] == kGamut && b.space[5] == kVertex);
    VebStateFlags g;   // current only, nothing on
    CHECK(veb_state(b.w, g, tables()) == MemStatus::Ok);
    CHECK(b.space[7] == ((2u << 8) | (1u << 7) | (1u << 6)));
  }
  {
    Batch b;
    VebStateFlags f;
    f.output_select = 3;
    CHECK(veb_state(b.w, f, tables()) == MemStatus::BadArgument);
    VeboxTables t = tables();
    t.iecp += 0x80;
    CHECK(veb_state(b.w, VebStateFlags{}, t) == MemStatus::BadArgument);
    t = tables();
    t.vertex = 0;
    CHECK(veb_state(b.w, VebStateFlags{}, t) == MemStatus::BadArgument);
    CHECK(b.w.count() == 0 && b.w.ok());
  }
  {
    Batch b;
    VeboxSurface s = nv12(kInput, 720, 480);
    s.tiled = true;
    s.pitch = 768;
    CHECK(veb_surface_state(b.w, s, false) == MemStatus::Ok);
    CHECK(b.space[0] == 0x74000004u && b.space[1] == 0);
    CHECK(b.space[2] == ((479u << 18) | (719u << 4)));
    CHECK(b.space[3] == ((4u << 28) | (1u << 27) | (767u << 3) | 2u | 1u));
    CHECK(b.space[4] == 480 && b.space[5] == 0);
    VeboxSurface r = rgba(kOutput, 720, 480);
    CHECK(veb_surface_state(b.w, r, true) == MemStatus::Ok);
    CHECK(b.space[7] == 1);
    CHECK(b.space[9] == ((8u << 28) | ((2880u - 1u) << 3)));
    CHECK(b.space[10] == 0 && b.space[11] == 0);
    VeboxSurface y = r;
    y.format = VeboxFormat::Yuy2;
    y.pitch = 1440;
    CHECK(veb_surface_state(b.w, y, false) == MemStatus::Ok);
    CHECK(b.space[15] == ((0u << 28) | (1439u << 3)));
  }
  {
    // Every rejection, with nothing written.
    Batch b;
    const VeboxSurface good = nv12(kInput, 64, 32);
    CHECK(check_vebox_surface(good) == MemStatus::Ok);
    VeboxSurface s = good;
    s.address = 0;
    CHECK(veb_surface_state(b.w, s, false) == MemStatus::BadArgument);
    s = good;
    s.width = 0;
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = good;
    s.width = 16385;
    s.pitch = 16448;
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s.width = 16384;
    CHECK(check_vebox_surface(s) == MemStatus::Ok);
    s = good;
    s.height = 16385;
    s.chroma_row = 16386;
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = good;
    s.pitch = 63;
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);   // below a row
    s = good;
    s.pitch = (1u << 17) + 1;
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = good;
    s.surface_width = 32;   // below the picture width
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = good;
    s.tiled = true;
    s.pitch = 192;   // not whole Y tiles
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s.pitch = 256;
    s.address = kInput + 0x200;   // not 4 KiB aligned
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = good;
    s.chroma_row = 31;   // inside the luma
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s.chroma_row = 33;   // odd
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s.chroma_row = 1u << 15;
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = rgba(kOutput, 64, 32);
    s.chroma_row = 32;   // only NV12 has a chroma plane
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = rgba(0xfff00000u, 1024, 512);   // runs past 4 GiB
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    s = good;
    s.format = VeboxFormat(7);
    CHECK(check_vebox_surface(s) == MemStatus::BadArgument);
    CHECK(b.w.count() == 0 && b.w.ok());
  }
  {
    // VEB_DNDI_IECP_STATE: the processed width and the eight slots.
    Batch b;
    VeboxSurface in = nv12(kInput, 100, 64);
    VeboxFrameStore st{1 * 4096, 2 * 4096, 3 * 4096, 4 * 4096, 5 * 4096, 6 * 4096, 7 * 4096, 8 * 4096};
    CHECK(vebox_process_width(in) == 100);   // limited to the allocated width (the picture's when not given)
    in.surface_width = 120;
    CHECK(vebox_process_width(in) == 120);
    in.surface_width = 128;
    CHECK(vebox_process_width(in) == 128);
    in.surface_width = 1024;
    in.pitch = 1024;
    CHECK(vebox_process_width(in) == 128);   // 100 rounded up to 64
    in.width = 129;
    CHECK(vebox_process_width(in) == 192);
    in.width = 100;
    CHECK(veb_dndi_iecp_state(b.w, in, st) == MemStatus::Ok);
    CHECK(b.space[0] == 0x74030008u && b.space[1] == 127);
    for (uint32_t i = 0; i < 8; ++i) CHECK(b.space[2 + i] == (i + 1) * 4096);
    VeboxFrameStore bad = st;
    bad.statistics = 0;
    CHECK(veb_dndi_iecp_state(b.w, in, bad) == MemStatus::BadArgument);
    bad = st;
    bad.previous_output |= 2;
    CHECK(veb_dndi_iecp_state(b.w, in, bad) == MemStatus::BadArgument);
    CHECK(b.w.count() == 10);
  }
  {
    // NoSpace: the writer keeps its state.
    std::vector<uint32_t> small(5, 0x55);
    IntelMemCommandWriter w(ArrayView<uint32_t>(small.data(), small.size()));
    CHECK(veb_state(w, VebStateFlags{}, tables()) == MemStatus::NoSpace);
    CHECK(veb_surface_state(w, nv12(kInput, 64, 32), false) == MemStatus::NoSpace);
    CHECK(veb_dndi_iecp_state(w, nv12(kInput, 64, 32), VeboxFrameStore{4, 4, 4, 4, 4, 4, 4, 4}) == MemStatus::NoSpace);
    CHECK(w.count() == 0 && w.ok() && small[0] == 0x55);
  }
}

void test_dndi_table() {
  // Each field's default at its bits reassembles the generated dwords (the companion's DN/DI table).
  uint32_t built[10] = {};
  for (const vebox::TableField& f : vebox::kDnDiFields) {
    CHECK(f.dword >= 1 && f.dword <= 9);
    CHECK(f.fits(f.value));
    CHECK((built[f.dword] & f.mask()) == 0);   // no two fields overlap
    built[f.dword] |= f.place(f.value);
  }
  for (uint32_t i = 0; i < 10; ++i) CHECK(built[i] == vebox::kDnDiDefaults[i]);
  // A few rows checked by hand against the companion: DW1 140 / 192 / 7 / 38, DW9 140 / 1 / 13 / 7.
  CHECK(vebox::kDnDiDefaults[1] == ((140u << 24) | (192u << 16) | (7u << 8) | 38u));
  CHECK(vebox::kDnDiDefaults[9] == ((140u << 16) | (1u << 12) | (13u << 6) | 7u));
  CHECK(vebox::kDnDiMcdiEnable.dword == 7 && vebox::kDnDiMcdiEnable.shift == 7);
  CHECK(vebox::kDnDiProgressiveDn.dword == 7 && vebox::kDnDiProgressiveDn.shift == 6);
  CHECK(vebox::kDnDiDnDiTopFirst.dword == 7 && vebox::kDnDiDnDiTopFirst.shift == 3);

  Pages p;
  VeboxDnDiBits bits;
  bits.motion_compensated = true;
  bits.deinterlace = true;
  bits.top_first = false;
  CHECK(fill_vebox_dndi_table(p.d(), bits) == MemStatus::Ok);
  CHECK(p.dndi[0] == 0);
  CHECK(p.dndi[7] == (vebox::kDnDiDefaults[7] | (1u << 7)));
  for (uint32_t i = 10; i < p.dndi.size(); ++i) CHECK(p.dndi[i] == 0);
  bits = VeboxDnDiBits{};   // progressive denoise, top first
  CHECK(fill_vebox_dndi_table(p.d(), bits) == MemStatus::Ok);
  CHECK(p.dndi[7] == (vebox::kDnDiDefaults[7] | (1u << 6) | (1u << 3)));
  for (uint32_t i = 1; i < 10; ++i) CHECK(i == 7 || p.dndi[i] == vebox::kDnDiDefaults[i]);
  std::vector<uint32_t> short_page(100, 7);
  CHECK(fill_vebox_dndi_table(ArrayView<uint32_t>(short_page.data(), short_page.size()), bits) == MemStatus::BadArgument);
  CHECK(short_page[0] == 7);
}

void test_procamp_csc() {
  uint32_t out[8];
  VeboxProcAmp amp;   // the defaults: contrast 1.0, brightness 0, cos term 1.0, sin term 0
  CHECK(encode_vebox_procamp(amp, out) == MemStatus::Ok);
  CHECK(out[0] == ((0x80u << 17) | 1u));
  CHECK(out[1] == (256u << 16));
  amp.brightness_q4 = -16;        // -1.0
  amp.contrast_q7 = 192;          // 1.5
  amp.saturation_q7 = 64;         // 0.5
  amp.cos_hue_q8 = 128;           // cos 60 degrees
  amp.sin_hue_q8 = -222;          // sin -60 degrees (0.866 x 256 = 221.7)
  CHECK(encode_vebox_procamp(amp, out) == MemStatus::Ok);
  CHECK(((out[0] >> 1) & 0xfff) == 0xff0u);
  CHECK(((out[0] >> 17) & 0x7ff) == 192);
  CHECK(fake_gen7_vebox::Vebox::sext(out[1] >> 16, 16) == 96);    // 0.5 x 1.5 x 0.5 x 256
  CHECK(fake_gen7_vebox::Vebox::sext(out[1], 16) == -167);        // -222 x 0.75 = -166.5, rounded away from zero
  VeboxProcAmp bad;
  bad.brightness_q4 = 2048;
  CHECK(encode_vebox_procamp(bad, out) == MemStatus::BadArgument);
  bad = VeboxProcAmp{};
  bad.brightness_q4 = -2049;
  CHECK(encode_vebox_procamp(bad, out) == MemStatus::BadArgument);
  bad.brightness_q4 = -2048;
  CHECK(encode_vebox_procamp(bad, out) == MemStatus::Ok);
  bad = VeboxProcAmp{};
  bad.contrast_q7 = 2048;
  CHECK(encode_vebox_procamp(bad, out) == MemStatus::BadArgument);
  bad = VeboxProcAmp{};
  bad.cos_hue_q8 = 257;
  CHECK(encode_vebox_procamp(bad, out) == MemStatus::BadArgument);
  bad = VeboxProcAmp{};
  bad.contrast_q7 = 2047;
  bad.saturation_q7 = 2047;   // 16 x 16 x 256 does not fit s7.8
  CHECK(encode_vebox_procamp(bad, out) == MemStatus::BadArgument);

  CHECK(encode_vebox_csc(kVeboxCscYuvToRgb601, out) == MemStatus::Ok);
  CHECK(out[0] == ((0u << 16) | (1192u << 3) | 1u));
  CHECK(out[1] == ((1192u << 13) | 1634u));
  CHECK(out[2] == ((uint32_t(-833 & 0x1fff) << 13) | uint32_t(-401 & 0x1fff)));
  CHECK(out[3] == ((2065u << 13) | 1192u));
  CHECK(out[4] == 0);
  CHECK(out[5] == uint32_t(-64 & 0x7ff) && out[6] == uint32_t(-512 & 0x7ff) && out[7] == uint32_t(-512 & 0x7ff));
  CHECK(encode_vebox_csc(kVeboxCscRgbToYuv601, out) == MemStatus::Ok);
  CHECK(out[0] == ((516u << 16) | (263u << 3) | 1u));
  CHECK(out[5] == (64u << 11) && out[6] == (512u << 11) && out[7] == (512u << 11));
  CHECK(encode_vebox_csc(kVeboxCscIdentity, out) == MemStatus::Ok);
  CHECK(out[0] == ((1024u << 3) | 1u) && out[2] == 1024u && out[4] == 1024u);
  VeboxCsc big = kVeboxCscIdentity;
  big.coefficient[4] = 4096;   // 4.0 is beyond s2.10
  CHECK(encode_vebox_csc(big, out) == MemStatus::BadArgument);
  big.coefficient[4] = -4096;
  CHECK(encode_vebox_csc(big, out) == MemStatus::Ok);
  big = kVeboxCscIdentity;
  big.output_offset[2] = 1024;
  CHECK(encode_vebox_csc(big, out) == MemStatus::BadArgument);
  big.output_offset[2] = -1024;
  CHECK(encode_vebox_csc(big, out) == MemStatus::Ok);

  // The CSC choice.
  CHECK(choose_vebox_csc(VeboxFormat::Nv12, VeboxFormat::Rgba, true) == VeboxCscKind::YuvToRgb);
  CHECK(choose_vebox_csc(VeboxFormat::Yuy2, VeboxFormat::Rgba, false) == VeboxCscKind::YuvToRgb);
  CHECK(choose_vebox_csc(VeboxFormat::Rgba, VeboxFormat::Nv12, false) == VeboxCscKind::RgbToYuv);
  CHECK(choose_vebox_csc(VeboxFormat::Nv12, VeboxFormat::Yuy2, true) == VeboxCscKind::Identity);
  CHECK(choose_vebox_csc(VeboxFormat::Nv12, VeboxFormat::Nv12, false) == VeboxCscKind::Identity);
  CHECK(choose_vebox_csc(VeboxFormat::Nv12, VeboxFormat::Nv12, true) == VeboxCscKind::None);
  CHECK(vebox_csc_matrix(VeboxCscKind::None) == nullptr);
  CHECK(vebox_csc_matrix(VeboxCscKind::Identity) == &kVeboxCscIdentity);
}

void test_iecp_table() {
  Pages p;
  VeboxIecpConfig none;
  CHECK(!none.enabled());
  CHECK(fill_vebox_iecp_table(p.i(), none) == MemStatus::Ok);
  for (uint32_t v : p.iecp) CHECK(v == 0);

  VeboxIecpConfig all;
  all.skin_tone = true;
  all.ste_factor = 6;
  all.ace = true;
  all.tcc = true;
  all.procamp = true;
  all.csc = VeboxCscKind::YuvToRgb;
  CHECK(fill_vebox_iecp_table(p.i(), all) == MemStatus::Ok);
  for (uint32_t i = 0; i < 15; ++i) CHECK(p.iecp[i] == vebox::kStdSteDefaults[i]);
  for (uint32_t i = 0; i < 14; ++i) CHECK(p.iecp[15 + i] == vebox::kSteCurveDwords[2][i]);
  for (uint32_t i = 0; i < 13; ++i) CHECK(p.iecp[29 + i] == vebox::kIecpAceValues[i]);
  for (uint32_t i = 0; i < 11; ++i) CHECK(p.iecp[42 + i] == vebox::kIecpTccValues[i]);
  CHECK(p.iecp[53] == ((0x80u << 17) | 1u) && p.iecp[54] == (256u << 16));
  uint32_t csc[8];
  CHECK(encode_vebox_csc(kVeboxCscYuvToRgb601, csc) == MemStatus::Ok);
  for (uint32_t i = 0; i < 8; ++i) CHECK(p.iecp[55 + i] == csc[i]);
  CHECK(p.iecp[63] == 0 && p.iecp[64] == 0x00030000u && p.iecp[65] == 0x00030000u);
  for (uint32_t i = 66; i < p.iecp.size(); ++i) CHECK(p.iecp[i] == 0);
  // Section 9's byte offsets.
  CHECK(vebox::kIecpAce.byte_offset == 116 && vebox::kIecpTcc.byte_offset == 168 && vebox::kIecpProcamp.byte_offset == 212 &&
        vebox::kIecpCsc.byte_offset == 220 && vebox::kIecpAoi.byte_offset == 252);
  // The STD/STE DW0 defaults hold V_Mid 154, U_Mid 110 and both enables.
  CHECK((vebox::kStdSteDefaults[0] >> 24) == 154 && ((vebox::kStdSteDefaults[0] >> 16) & 0xff) == 110 &&
        (vebox::kStdSteDefaults[0] & 3) == 3);

  // The curve by factor: 0, 3, 6, 9, and set 0 for any other value.
  const uint8_t factors[] = {0, 3, 6, 9, 5, 200};
  const uint32_t sets[] = {0, 1, 2, 3, 0, 0};
  for (uint32_t k = 0; k < 6; ++k) {
    VeboxIecpConfig c;
    c.skin_tone = true;
    c.ste_factor = factors[k];
    CHECK(fill_vebox_iecp_table(p.i(), c) == MemStatus::Ok);
    for (uint32_t i = 0; i < 14; ++i) CHECK(p.iecp[15 + i] == vebox::kSteCurveDwords[sets[k]][i]);
    CHECK(p.iecp[29] == 0 && p.iecp[55] == 0 && p.iecp[64] == 0x00030000u);
  }

  // A bad ProcAmp leaves the page as it was.
  std::fill(p.iecp.begin(), p.iecp.end(), 0x12345678u);
  VeboxIecpConfig bad;
  bad.procamp = true;
  bad.amp.contrast_q7 = 4000;
  CHECK(fill_vebox_iecp_table(p.i(), bad) == MemStatus::BadArgument);
  for (uint32_t v : p.iecp) CHECK(v == 0x12345678u);
  bad = VeboxIecpConfig{};
  bad.csc = VeboxCscKind(9);
  CHECK(fill_vebox_iecp_table(p.i(), bad) == MemStatus::BadArgument);
  std::vector<uint32_t> short_page(96, 0);
  CHECK(fill_vebox_iecp_table(ArrayView<uint32_t>(short_page.data(), short_page.size()), all) == MemStatus::BadArgument);
}

uint8_t clamp8(double v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : lround(v)); }

// Section 19's test: a CSC-only pass, run on the model, matches the BT.601 formula (video range) within rounding.
void test_csc_pass(VeboxFormat in_format) {
  const Gen7Variant hsw = variant(0x0412);
  fake_gen7_vebox::Vebox model(kBase, kMemory);
  IntelGen7VeboxStream stream(hsw, scratch(), tables());
  const uint32_t w = 96, h = 40;
  VeboxSurface in = in_format == VeboxFormat::Nv12 ? nv12(kInput, w, h) : VeboxSurface{};
  if (in_format == VeboxFormat::Yuy2) {
    in.address = kInput;
    in.width = w;
    in.height = h;
    in.pitch = w * 2;
    in.format = VeboxFormat::Yuy2;
  }
  // Y sweeps 0..255 along x, Cb and Cr along y and x so every sample combination near the extremes appears.
  const auto Y = [](uint32_t x, uint32_t y) { return uint8_t((x * 255u / 95u + y) & 0xff); };
  const auto Cb = [](uint32_t x, uint32_t y) { return uint8_t((y * 255u / 39u) ^ (x & 0x10)); };
  const auto Cr = [](uint32_t x, uint32_t y) { return uint8_t(255u - (x * 255u / 95u) + (y & 7)); };
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t cx = x & ~1u, cy = in_format == VeboxFormat::Nv12 ? y & ~1u : y;
      if (in_format == VeboxFormat::Nv12) {
        *model.at(in.address + y * in.pitch + x) = Y(x, y);
        *model.at(in.address + (in.chroma_row + y / 2) * in.pitch + cx) = Cb(cx, cy);
        *model.at(in.address + (in.chroma_row + y / 2) * in.pitch + cx + 1) = Cr(cx, cy);
      } else {
        uint8_t* pair = model.at(in.address + y * in.pitch + cx * 2);
        pair[(x & 1) * 2] = Y(x, y);
        pair[1] = Cb(cx, cy);
        pair[3] = Cr(cx, cy);
      }
    }
  }
  const VeboxSurface out = rgba(kOutput, w, h);
  Batch b;
  VeboxFrameInfo info;
  CHECK(stream.build_frame(b.w, ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(model.at(kDndi)), veb::kTablePageDwords),
                           ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(model.at(kIecp)), veb::kTablePageDwords), in, 0, out,
                           VeboxFilters{}, &info) == MemStatus::Ok);
  CHECK(info.csc == VeboxCscKind::YuvToRgb && info.state.iecp && !info.state.denoise && !info.state.deinterlace);
  CHECK(info.store.current_output == kOutput && info.state.output_select == veb::kOutputCurrentOnly);
  CHECK(b.w.count() == veb::kFrameDwords || b.w.count() == veb::kFrameDwords + 1);
  CHECK((b.w.count() & 1) == 0);
  CHECK(model.parse(b.space.data(), uint32_t(b.w.count())));
  CHECK(model.frame().in.format == vebox_format_code(in_format) && model.frame().out.format == 8);
  CHECK(model.frame().slots[0] == kInput && model.frame().slots[5] == kOutput);
  CHECK(model.run_csc());
  CHECK(model.errors() == 0);
  int worst = 0;
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t cx = x & ~1u, cy = in_format == VeboxFormat::Nv12 ? y & ~1u : y;
      const double yy = 1.164 * (Y(x, y) - 16.0), u = Cb(cx, cy) - 128.0, v = Cr(cx, cy) - 128.0;
      const uint8_t ref[3] = {clamp8(yy + 1.596 * v), clamp8(yy - 0.392 * u - 0.813 * v), clamp8(yy + 2.017 * u)};
      const uint8_t* px = model.at(kOutput + y * out.pitch + x * 4);
      for (int c = 0; c < 3; ++c) {
        const int d = abs(int(px[c]) - int(ref[c]));
        worst = d > worst ? d : worst;
      }
      CHECK(px[3] == 255);
    }
  }
  CHECK(worst <= 1);
  if (worst > 1) printf("  worst BT.601 difference %d (%s)\n", worst, in_format == VeboxFormat::Nv12 ? "NV12" : "YUY2");
}

struct StreamRig {
  fake_gen7_vebox::Vebox model{kBase, kMemory};
  Pages p;
  IntelGen7VeboxStream stream{variant(0x0412), scratch(), tables()};
  MemStatus frame(Batch& b, const VeboxSurface& in, uint32_t ref, const VeboxSurface& out, const VeboxFilters& f, VeboxFrameInfo* i) {
    const MemStatus st = stream.build_frame(b.w, p.d(), p.i(), in, ref, out, f, i);
    if (st == MemStatus::Ok) {
      CHECK(model.parse(b.space.data(), uint32_t(b.w.count())));
      CHECK(model.errors() == 0);
    }
    return st;
  }
};

void test_deinterlace_sequence(VeboxDeinterlace mode) {
  StreamRig r;
  const VeboxSurface f0 = nv12(kInput, 720, 480), f1 = nv12(kInput2, 720, 480), out = nv12(kOutput, 720, 480);
  VeboxFilters filt;
  filt.deinterlace = mode;
  filt.denoise = true;
  filt.top_field_first = false;   // bottom field first
  VeboxFrameInfo i;

  // Frame 0, first field (bottom): the stream's first frame.
  filt.top_field = false;
  Batch b0;
  CHECK(r.frame(b0, f0, 0, out, filt, &i) == MemStatus::Ok);
  CHECK(i.state.first_frame && !i.second_field && i.state.deinterlace && i.state.denoise);
  CHECK(i.state.output_select == veb::kOutputCurrentOnly && i.store.current_output == kOutput);
  CHECK(i.store.previous_output == kPrevScratch && i.store.denoised_output == kDnScratch);
  CHECK(i.store.stmm_output == kStmm0 && i.store.stmm_input == kStmm1);
  CHECK(i.store.current_input == kInput && i.store.previous_input == kInput);
  CHECK(!i.dndi.top_first);   // first frame: the processed field (bottom)
  CHECK(i.dndi.motion_compensated == (mode == VeboxDeinterlace::MotionCompensated) && i.dndi.deinterlace);
  CHECK(i.csc == VeboxCscKind::None && !i.state.iecp);
  CHECK((r.p.dndi[7] & (1u << 6)) == 0 && ((r.p.dndi[7] >> 7) & 1) == (mode == VeboxDeinterlace::MotionCompensated));
  CHECK((r.p.dndi[7] & (1u << 3)) == 0);
  CHECK((r.model.frame().veb_dw1 & veb::kFirstFrame) != 0);

  // Frame 0, second field (top): the first field had no reference, so still a first frame; the same STMM roles.
  filt.top_field = true;
  Batch b1;
  CHECK(r.frame(b1, f0, 0, out, filt, &i) == MemStatus::Ok);
  CHECK(i.second_field && i.state.first_frame);
  CHECK(i.store.stmm_output == kStmm0 && i.dndi.top_first);   // the processed field is the top one
  // The second field must name the first field's frame.
  Batch bx;
  CHECK(r.stream.build_frame(bx.w, r.p.d(), r.p.i(), f1, kInput, out, filt, nullptr) == MemStatus::BadArgument);
  CHECK(bx.w.count() == 0);

  // Frame 1 needs its forward reference.
  filt.top_field = false;
  Batch b2;
  const uint64_t frames = r.stream.frames();
  std::fill(r.p.dndi.begin(), r.p.dndi.end(), 0xabababab);
  CHECK(r.stream.build_frame(b2.w, r.p.d(), r.p.i(), f1, 0, out, filt, nullptr) == MemStatus::BadArgument);
  CHECK(b2.w.count() == 0 && r.stream.frames() == frames && r.p.dndi[3] == 0xabababab);

  // Frame 1, first field with the reference: both frames out, this call's output is the previous-frame slot; STMM swapped.
  CHECK(r.frame(b2, f1, kInput, out, filt, &i) == MemStatus::Ok);
  CHECK(!i.state.first_frame && !i.second_field);
  CHECK(i.state.output_select == veb::kOutputBothFrames);
  CHECK(i.store.previous_output == kOutput && i.store.current_output == kCurScratch);
  CHECK(i.store.stmm_output == kStmm1 && i.store.stmm_input == kStmm0);
  CHECK(i.store.current_input == kInput2 && i.store.previous_input == kInput);
  CHECK(!i.dndi.top_first);   // the stream's order: bottom first
  CHECK(r.model.frame().slots[6] == kOutput && r.model.frame().slots[3] == kStmm1);

  // Frame 1, second field: the current-frame slot.
  filt.top_field = true;
  Batch b3;
  CHECK(r.frame(b3, f1, 0, out, filt, &i) == MemStatus::Ok);
  CHECK(i.second_field && !i.state.first_frame && i.state.output_select == veb::kOutputBothFrames);
  CHECK(i.store.current_output == kOutput && i.store.previous_output == kPrevScratch);
  CHECK(i.store.previous_input == kInput && i.store.stmm_output == kStmm1);
  CHECK(!i.dndi.top_first);

  // Frame 2: the pair swaps back.
  filt.top_field = false;
  Batch b4;
  CHECK(r.frame(b4, f0, kInput2, out, filt, &i) == MemStatus::Ok);
  CHECK(i.store.stmm_output == kStmm0 && i.store.stmm_input == kStmm1);
  CHECK(r.stream.frames() == 5);

  // After a reset the next frame is a first frame again.
  r.stream.reset();
  Batch b5;
  CHECK(r.frame(b5, f1, kInput, out, filt, &i) == MemStatus::Ok);
  CHECK(i.state.first_frame && i.store.stmm_output == kStmm0 && i.state.output_select == veb::kOutputCurrentOnly);
}

void test_stream_rules() {
  {
    // Bob: always a first frame, current output only, the processed field gives the order.
    StreamRig r;
    const VeboxSurface in = nv12(kInput, 64, 32), out = nv12(kOutput, 64, 32);
    VeboxFilters f;
    f.deinterlace = VeboxDeinterlace::Bob;
    f.top_field_first = true;
    f.top_field = true;
    VeboxFrameInfo i;
    Batch b0, b1, b2;
    CHECK(r.frame(b0, in, 0, out, f, &i) == MemStatus::Ok);
    CHECK(i.state.first_frame && i.state.output_select == veb::kOutputCurrentOnly && i.dndi.top_first);
    f.top_field = false;
    CHECK(r.frame(b1, in, 0, out, f, &i) == MemStatus::Ok);
    CHECK(i.second_field && i.state.first_frame && !i.dndi.top_first && i.store.current_output == kOutput);
    f.top_field = true;
    CHECK(r.frame(b2, nv12(kInput2, 64, 32), kInput, out, f, &i) == MemStatus::Ok);
    CHECK(i.state.first_frame && i.store.previous_input == kInput2);   // bob ignores the reference
  }
  {
    // Denoise only, same format: the denoised slot, no IECP; temporal denoise reads the reference.
    StreamRig r;
    const VeboxSurface in = nv12(kInput, 64, 32), out = nv12(kOutput, 64, 32);
    VeboxFilters f;
    f.denoise = true;
    VeboxFrameInfo i;
    Batch b0, b1;
    CHECK(r.frame(b0, in, 0, out, f, &i) == MemStatus::Ok);
    CHECK(i.store.denoised_output == kOutput && i.store.current_output == kCurScratch && !i.state.iecp && !i.state.first_frame);
    CHECK(i.csc == VeboxCscKind::None && (r.p.dndi[7] & (1u << 6)) != 0);   // progressive DN
    for (uint32_t v : r.p.iecp) CHECK(v == 0);
    CHECK(r.frame(b1, nv12(kInput2, 64, 32), kInput, out, f, &i) == MemStatus::Ok);
    CHECK(i.store.previous_input == kInput && i.store.stmm_output == kStmm1);
    // Denoise with a format change: CSC on, the output in the current slot.
    Batch b2;
    CHECK(r.frame(b2, in, kInput2, rgba(kOutput, 64, 32), f, &i) == MemStatus::Ok);
    CHECK(i.csc == VeboxCscKind::YuvToRgb && i.state.iecp && i.store.current_output == kOutput && i.store.denoised_output == kDnScratch);
    // Denoise with ProcAmp, same format: no CSC, IECP on.
    f.iecp.procamp = true;
    Batch b3;
    CHECK(r.frame(b3, in, kInput, out, f, &i) == MemStatus::Ok);
    CHECK(i.csc == VeboxCscKind::None && i.state.iecp && i.store.current_output == kOutput);
    CHECK(r.p.iecp[53] == ((0x80u << 17) | 1u) && r.p.iecp[55] == 0 && r.p.iecp[64] == 0x00030000u);
  }
  {
    // No filter: a CSC-only pass with the identity matrix.
    StreamRig r;
    VeboxFrameInfo i;
    Batch b;
    CHECK(r.frame(b, nv12(kInput, 64, 32), 0, nv12(kOutput, 64, 32), VeboxFilters{}, &i) == MemStatus::Ok);
    CHECK(i.csc == VeboxCscKind::Identity && i.state.iecp && (r.p.iecp[55] & 1) != 0);
  }
  {
    // Failure paths: nothing written, the stream does not advance.
    const VeboxSurface in = nv12(kInput, 64, 32), out = nv12(kOutput, 64, 32);
    Pages p;
    Batch b;
    IntelGen7VeboxStream ivb(variant(0x0162), scratch(), tables());
    CHECK(ivb.build_frame(b.w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::Unsupported);
    IntelGen7VeboxStream byt(variant(0x0f31), scratch(), tables());
    CHECK(byt.build_frame(b.w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::Unsupported);
    VeboxScratch s = scratch();
    s.stmm[1] = s.stmm[0];
    IntelGen7VeboxStream same(variant(0x0412), s, tables());
    CHECK(same.build_frame(b.w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);
    s = scratch();
    s.stmm[0] += 0x100;   // not tile aligned
    IntelGen7VeboxStream unaligned(variant(0x0412), s, tables());
    CHECK(unaligned.build_frame(b.w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);
    s = scratch();
    s.statistics = 0;
    IntelGen7VeboxStream nostats(variant(0x0412), s, tables());
    CHECK(nostats.build_frame(b.w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);
    VeboxTables t = tables();
    t.gamut = 0;
    IntelGen7VeboxStream notables(variant(0x0412), scratch(), t);
    CHECK(notables.build_frame(b.w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);

    IntelGen7VeboxStream st(variant(0x0412), scratch(), tables());
    CHECK(st.build_frame(b.w, p.d(), p.i(), in, 0, nv12(kOutput, 64, 34), VeboxFilters{}, nullptr) == MemStatus::BadArgument);
    VeboxFilters bad;
    bad.deinterlace = VeboxDeinterlace(9);
    CHECK(st.build_frame(b.w, p.d(), p.i(), in, 0, out, bad, nullptr) == MemStatus::BadArgument);
    bad = VeboxFilters{};
    bad.iecp.procamp = true;
    bad.iecp.amp.brightness_q4 = 5000;
    CHECK(st.build_frame(b.w, p.d(), p.i(), in, 0, out, bad, nullptr) == MemStatus::BadArgument);
    CHECK(st.build_frame(b.w, p.d(), p.i(), in, 2, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);   // unaligned reference
    VeboxSurface broken = in;
    broken.pitch = 1;
    CHECK(st.build_frame(b.w, p.d(), p.i(), broken, 0, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);
    CHECK(st.build_frame(b.w, p.d().first(1000), p.i(), in, 0, out, VeboxFilters{}, nullptr) == MemStatus::BadArgument);
    // A second field before any frame.
    VeboxFilters second;
    second.deinterlace = VeboxDeinterlace::MotionAdaptive;
    second.top_field = false;
    CHECK(st.build_frame(b.w, p.d(), p.i(), in, 0, out, second, nullptr) == MemStatus::BadArgument);
    CHECK(b.w.count() == 0 && b.w.ok() && st.frames() == 0);
    for (uint32_t v : p.dndi) CHECK(v == 0xdeadbeef);
    for (uint32_t v : p.iecp) CHECK(v == 0xdeadbeef);

    // NoSpace at every size short of a frame (with the odd start that needs a pad).
    for (uint32_t room = 0; room < veb::kFrameDwords + 2; ++room) {
      for (uint32_t start = 0; start < 2; ++start) {
        std::vector<uint32_t> space(room + start, 0x77);
        IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
        for (uint32_t k = 0; k < start; ++k) (void)w.emit(0);
        const uint32_t pad = (start + veb::kFrameDwords) & 1u;
        const MemStatus result = st.build_frame(w, p.d(), p.i(), in, 0, out, VeboxFilters{}, nullptr);
        if (room < veb::kFrameDwords + pad) {
          CHECK(result == MemStatus::NoSpace);
          CHECK(w.count() == start && w.ok() && st.frames() == 0 && p.dndi[0] == 0xdeadbeef);
        } else {
          CHECK(result == MemStatus::Ok);
          CHECK(w.count() == start + veb::kFrameDwords + pad && ((w.count() & 1) == 0));
          st.reset();
          std::fill(p.dndi.begin(), p.dndi.end(), 0xdeadbeef);
        }
      }
    }
  }
}

}  // namespace

int main() {
  test_formats();
  test_commands();
  test_dndi_table();
  test_procamp_csc();
  test_iecp_table();
  test_csc_pass(VeboxFormat::Nv12);
  test_csc_pass(VeboxFormat::Yuy2);
  test_deinterlace_sequence(VeboxDeinterlace::MotionAdaptive);
  test_deinterlace_sequence(VeboxDeinterlace::MotionCompensated);
  test_stream_rules();
  if (g_failed != 0) {
    printf("IntelGen7VeboxTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelGen7VeboxTest: all passed\n");
  return 0;
}
