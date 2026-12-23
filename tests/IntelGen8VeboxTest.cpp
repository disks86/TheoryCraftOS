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

// The VEBOX commands of docs/Hardware/Intel/Gen8Broadwell.md 13.6, dword by dword against values typed from the document: VEBOX_STATE,
// the two VEBOX_SURFACE_STATEs, VEB_DI_IECP with the rounded ending X, the frame sequence between two MI_FLUSH_DWs, the table placement
// rules, the IECP part offsets, the statistics layout and the history a session carries; every refusal writes nothing.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vebox.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen8VeboxTables tables() { return {0x100000, 0x101000, 0x102000, 0x100103000ull}; }

Gen8VeboxSurface nv12(uint32_t w, uint32_t h) {
  Gen8VeboxSurface s;
  s.width = w;
  s.height = h;
  s.format = 4;   // PLANAR4208
  s.interleave_chroma = true;
  s.pitch = 2048;
  s.tiled = true;
  s.y_tile_walk = true;
  s.u_y_offset = 1088;
  s.v_y_offset = 1088;
  return s;
}

void test_tables_and_layout() {
  CHECK(gen8_vebox_tables_ok(tables()));
  Gen8VeboxTables t = tables();
  t.gamut = t.iecp;
  CHECK(!gen8_vebox_tables_ok(t));   // two tables in one page
  t = tables();
  t.vertex = 0x103800;
  CHECK(!gen8_vebox_tables_ok(t));   // not page aligned
  t = tables();
  t.dndi = 0;
  CHECK(!gen8_vebox_tables_ok(t));
  // The IECP parts add up to 97 dwords.
  CHECK(vebox_iecp_offset(10) == kVeboxIecpDwords);
  CHECK(vebox_iecp_offset(1) == 29 && vebox_iecp_offset(2) == 42 && vebox_iecp_offset(4) == 55 && vebox_iecp_offset(9) == 89);
  CHECK(kVeboxDndiDwords * 4 <= kVeboxTablePage && kVeboxVertexDwords * 4 <= kVeboxTablePage);
  CHECK(gen8_vebox_statistics_bytes(Gen8Platform::Broadwell) == 2 * 288 * 4);
  CHECK(kVeboxFilmModeOffset == 0x400 && kVeboxGlobalNoiseOffset == 0x42c && kVeboxSkinToneOffset == 0x444);
  CHECK(kVeboxSkinToneOffset < 288 * 4 * 2);
}

void test_state() {
  Gen8VeboxState s;
  s.di_output = Gen8DiOutput::CurrentOnly;
  s.first_frame = true;
  s.di = s.dn = s.iecp = true;
  s.tables = tables();
  uint32_t d[12];
  CHECK(gen8_vebox_state(s, d) == MemStatus::Ok);
  // DW1: 2 << 8 | 1 << 7 | 1 << 6 | 1 << 5 | DI 1 << 4 | DN 1 << 3 | IECP 1 << 2.
  const uint32_t want[12] = {0x7402000a, 0x2fc, 0x100000, 0, 0x101000, 0, 0x102000, 0, 0x103000, 0x1, 0, 0};
  for (uint32_t i = 0; i < 12; ++i) CHECK(d[i] == want[i]);
  s.gamut_compression = s.gamut_expansion = true;
  s.average_444_to_422 = s.average_422_to_420 = false;
  s.di_output = Gen8DiOutput::BothFrames;
  CHECK(gen8_vebox_state(s, d) == MemStatus::Ok && d[1] == 0x3f);
  s.tables.iecp = 0x101004;
  CHECK(gen8_vebox_state(s, d) == MemStatus::BadArgument);
}

void test_surface() {
  uint32_t d[7];
  CHECK(gen8_vebox_surface_state(nv12(1920, 1080), false, d) == MemStatus::Ok);
  // DW2: 1079 << 18 | 1919 << 4. DW3: 4 << 28 | interleave 1 << 27 | 2047 << 3 | tiled 1 << 1 | Y walk 1.
  const uint32_t want[7] = {0x74000005, 0, 0x10dc77f0, 0x48003ffb, 1088, 1088, 0};
  for (uint32_t i = 0; i < 7; ++i) CHECK(d[i] == want[i]);
  CHECK(gen8_vebox_surface_state(nv12(1920, 1080), true, d) == MemStatus::Ok && d[1] == 1);
  Gen8VeboxSurface bad = nv12(16385, 16);
  CHECK(gen8_vebox_surface_state(bad, false, d) == MemStatus::BadArgument);
  bad = nv12(64, 64);
  bad.pitch = 0;
  CHECK(gen8_vebox_surface_state(bad, false, d) == MemStatus::BadArgument);
  bad = nv12(64, 64);
  bad.format = 16;
  CHECK(gen8_vebox_surface_state(bad, false, d) == MemStatus::BadArgument);
  bad = nv12(64, 64);
  bad.u_y_offset = 1u << 15;
  CHECK(gen8_vebox_surface_state(bad, false, d) == MemStatus::BadArgument);
}

Gen8VeboxFrame frame() {
  Gen8VeboxFrame f;
  f.width = 1900;
  f.surface_width = 1920;
  f.mocs = 0x78;
  f.current_input = 0x200000;
  f.previous_input = 0x300000;
  f.stmm_input = 0x400000;
  f.stmm_output = 0x500000;
  f.denoised_output = 0x600000;
  f.current_output = 0x700000;
  f.previous_output = 0;   // unused
  f.statistics = 0x12345000ull | (1ull << 40);
  return f;
}

void test_di_iecp() {
  uint32_t d[20];
  CHECK(gen8_veb_di_iecp(frame(), d) == MemStatus::Ok);
  // 1900 rounds to 1920 (within the surface): ending X 1919.
  const uint32_t want[20] = {0x74030012, 1919, 0x200078, 0, 0x300078, 0, 0x400078, 0, 0x500078, 0, 0x600078, 0, 0x700078, 0, 0, 0,
                             0x12345078, 0x100, 0, 0};
  for (uint32_t i = 0; i < 20; ++i) CHECK(d[i] == want[i]);
  Gen8VeboxFrame f = frame();
  f.width = 1910;
  f.surface_width = 1912;   // rounding to 1920 would pass the surface: clamped
  CHECK(gen8_veb_di_iecp(f, d) == MemStatus::Ok && d[1] == 1911);
  f = frame();
  f.width = 64;
  CHECK(gen8_veb_di_iecp(f, d) == MemStatus::Ok && d[1] == 63);
  f = frame();
  f.width = 2000;   // wider than the surface
  CHECK(gen8_veb_di_iecp(f, d) == MemStatus::BadArgument);
  f = frame();
  f.stmm_output = 0x500800;
  CHECK(gen8_veb_di_iecp(f, d) == MemStatus::BadArgument);
  f = frame();
  f.current_input = 0;
  CHECK(gen8_veb_di_iecp(f, d) == MemStatus::BadArgument);
  f = frame();
  f.mocs = 0x80;
  CHECK(gen8_veb_di_iecp(f, d) == MemStatus::BadArgument);
}

void test_frame() {
  Gen8VeboxState s;
  s.dn = true;
  s.tables = tables();
  std::vector<uint32_t> buf(IntelGen8Vebox::kFrameDwords, 0xDEADBEEFu);
  IntelMemCommandWriter w(ArrayView<uint32_t>(buf.data(), buf.size()));
  CHECK(IntelGen8Vebox::emit_frame(w, s, nv12(1920, 1080), nv12(1920, 1080), frame()) == MemStatus::Ok);
  CHECK(w.count() == 54);
  // MI_FLUSH_DW (4 dwords), VEBOX_STATE at 4, surfaces at 16 and 23, VEB_DI_IECP at 30, MI_FLUSH_DW at 50.
  CHECK(buf[0] == 0x13000002 && buf[1] == 0 && buf[4] == 0x7402000a && buf[16] == 0x74000005 && buf[17] == 0 && buf[23] == 0x74000005 &&
        buf[24] == 1 && buf[30] == 0x74030012 && buf[50] == 0x13000002);
  std::vector<uint32_t> small(53, 0xDEADBEEFu);
  IntelMemCommandWriter ws(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(IntelGen8Vebox::emit_frame(ws, s, nv12(1920, 1080), nv12(1920, 1080), frame()) == MemStatus::NoSpace);
  for (uint32_t v : small) CHECK(v == 0xDEADBEEFu);
  std::vector<uint32_t> b2(60, 0xDEADBEEFu);
  IntelMemCommandWriter w2(ArrayView<uint32_t>(b2.data(), b2.size()));
  Gen8VeboxFrame bad = frame();
  bad.width = 0;
  CHECK(IntelGen8Vebox::emit_frame(w2, s, nv12(1920, 1080), nv12(1920, 1080), bad) == MemStatus::BadArgument && w2.count() == 0);
}

void test_session() {
  Gen8VeboxSession session(0x800000, 0x900000, 0xa00000);
  Gen8VeboxFrame f;
  Gen8VeboxState s;
  session.next(0x1000000, &f, &s);
  CHECK(s.first_frame && f.current_input == 0x1000000 && f.previous_input == 0x1000000 && f.stmm_input == 0x800000 &&
        f.stmm_output == 0x900000 && f.statistics == 0xa00000);
  session.next(0x2000000, &f, &s);
  CHECK(!s.first_frame && f.previous_input == 0x1000000 && f.stmm_input == 0x900000 && f.stmm_output == 0x800000 && f.statistics == 0xa00000);
  session.next(0x3000000, &f, &s);
  CHECK(f.previous_input == 0x2000000 && f.stmm_input == 0x800000);
  session.restart();
  session.next(0x4000000, &f, &s);
  CHECK(s.first_frame && f.previous_input == 0x4000000 && session.frames() == 1);
}

}  // namespace

int main() {
  test_tables_and_layout();
  test_state();
  test_surface();
  test_di_iecp();
  test_frame();
  test_session();
  if (g_failed) {
    printf("IntelGen8VeboxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8VeboxTest: all passed\n");
  return 0;
}
