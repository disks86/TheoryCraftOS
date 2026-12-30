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

// The packet field tables generated from the Commands and Structures companions (IntelGen8Packets.hpp) and the packer over them
// (IntelGen8Pack.hpp): field positions spot-checked against values typed from the companions' tables, packing and unpacking of
// unsigned, signed, float, fixed-point and address fields (fields across a dword boundary, 64-bit fields that start inside a dword,
// array elements by base bit), and every refusal (a value too wide, a misaligned address, a negative fixed value in an unsigned field,
// a field outside the view), with nothing outside the field and nothing at all after a refusal being written. The surface format table
// (IntelGen8Formats.hpp) is checked against format numbers typed from the Formats companion.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Packets.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ArrayView<uint32_t> view(std::vector<uint32_t>& v) { return ArrayView<uint32_t>(v.data(), v.size()); }
ArrayView<const uint32_t> cview(const std::vector<uint32_t>& v) { return ArrayView<const uint32_t>(v.data(), v.size()); }

// Positions typed from the companions (DW, bits).
void test_positions() {
  // Commands companion, 3DSTATE_VS: DW1 31:6 kernel start pointer (to DW2), DW3 25:18 binding table entry count, DW6 16:11 URB read
  // length, DW6 24:20 dispatch GRF start, DW7 0 enable, DW7 2 SIMD8 enable, DW7 31:23 maximum threads, DW8 20:16 output length.
  CHECK(pkt::c3dstate_vs::kDw0 == 0x78100007u);
  CHECK(pkt::c3dstate_vs::kKernelStartPointer.bit == 38 && pkt::c3dstate_vs::kKernelStartPointer.width == 58);
  CHECK(pkt::c3dstate_vs::kBindingTableEntryCount.bit == 3 * 32 + 18 && pkt::c3dstate_vs::kBindingTableEntryCount.width == 8);
  CHECK(pkt::c3dstate_vs::kVertexUrbEntryReadLength.bit == 6 * 32 + 11 && pkt::c3dstate_vs::kVertexUrbEntryReadLength.width == 6);
  CHECK(pkt::c3dstate_vs::kDispatchGrfStartRegisterForUrbData.bit == 6 * 32 + 20);
  CHECK(pkt::c3dstate_vs::kEnable.bit == 7 * 32 && pkt::c3dstate_vs::kSimd8DispatchEnable.bit == 7 * 32 + 2);
  CHECK(pkt::c3dstate_vs::kMaximumNumberOfThreads.bit == 7 * 32 + 23 && pkt::c3dstate_vs::kMaximumNumberOfThreads.width == 9);
  CHECK(pkt::c3dstate_vs::kVertexUrbEntryOutputLength.bit == 8 * 32 + 16);
  // 3DSTATE_PS: DW6 0/1/2 the 8/16/32 pixel dispatch enables, DW6 31:23 threads per PSD, DW7 22:16 GRF start 0; 12 dwords.
  CHECK(pkt::c3dstate_ps::kDw0 == 0x7820000au);
  CHECK(pkt::c3dstate_ps::k8PixelDispatchEnable.bit == 6 * 32 && pkt::c3dstate_ps::k32PixelDispatchEnable.bit == 6 * 32 + 2);
  CHECK(pkt::c3dstate_ps::kMaximumNumberOfThreadsPerPsd.bit == 6 * 32 + 23);
  CHECK(pkt::c3dstate_ps::kDispatchGrfStartRegisterForConstantSetupData0.bit == 7 * 32 + 16);
  // 3DSTATE_RASTER DW1 17:16 cull mode (0 BOTH, 1 NONE, 2 FRONT, 3 BACK), DW1 21 front winding.
  CHECK(pkt::c3dstate_raster::kCullMode.bit == 48 && pkt::c3dstate_raster::kCullModeBoth == 0 && pkt::c3dstate_raster::kCullModeNone == 1 &&
        pkt::c3dstate_raster::kCullModeFront == 2 && pkt::c3dstate_raster::kCullModeBack == 3);
  CHECK(pkt::c3dstate_raster::kFrontWinding.bit == 53 && pkt::c3dstate_raster::kFrontWindingCounterClockwise == 1);
  // 3DSTATE_SF DW2 27:18 line width u3.7.
  CHECK(pkt::c3dstate_sf::kLineWidth.bit == 2 * 32 + 18 && pkt::c3dstate_sf::kLineWidth.width == 10 &&
        pkt::c3dstate_sf::kLineWidth.kind == pkt::Kind::UFixed && pkt::c3dstate_sf::kLineWidth.fraction == 7);
  // VERTEX_ELEMENT_STATE: DW0 11:0 offset, 24:16 format, 25 valid, 31:26 buffer index; DW1 30:28 .. 18:16 the component controls.
  CHECK(pkt::vertex_element_state::kSourceElementOffset.bit == 0 && pkt::vertex_element_state::kSourceElementFormat.bit == 16 &&
        pkt::vertex_element_state::kValid.bit == 25 && pkt::vertex_element_state::kVertexBufferIndex.bit == 26);
  CHECK(pkt::vertex_element_state::kComponent0Control.bit == 32 + 28 && pkt::vertex_element_state::kComponent3Control.bit == 32 + 16);
  CHECK(pkt::c3dstate_vertex_elements::kArray.first_dword == 1 && pkt::c3dstate_vertex_elements::kArray.element_bits == 64);
  // RENDER_SURFACE_STATE: DW0 31:29 type, 26:18 format, 13:12 tile mode; DW2 13:0 width, 29:16 height; DW3 17:0 pitch; DW8-9 base.
  CHECK(pkt::render_surface_state::kSurfaceType.bit == 29 && pkt::render_surface_state::kSurfaceFormat.bit == 18 &&
        pkt::render_surface_state::kTileMode.bit == 12);
  CHECK(pkt::render_surface_state::kWidth.bit == 64 && pkt::render_surface_state::kHeight.bit == 80 && pkt::render_surface_state::kSurfacePitch.bit == 96);
  CHECK(pkt::render_surface_state::kSurfaceBaseAddress.bit == 256 && pkt::render_surface_state::kSurfaceBaseAddress.width == 64);
  // Enumerations: COMPAREFUNCTION 0 ALWAYS, 1 NEVER, 4 LEQUAL; BLENDFACTOR 1 ONE, 17 ZERO; 3D_Prim_Topo_Type 4 TRILIST, 15 RECTLIST.
  CHECK(pkt::enums::c3d_compare_function::kAlways == 0 && pkt::enums::c3d_compare_function::kNever == 1 &&
        pkt::enums::c3d_compare_function::kLequal == 4);
  CHECK(pkt::enums::c3d_color_buffer_blend_factor::kOne == 1 && pkt::enums::c3d_color_buffer_blend_factor::kZero == 17);
  CHECK(pkt::enums::c3d_prim_topo_type::kTrilist == 4 && pkt::enums::c3d_prim_topo_type::kRectlist == 15);
  // Formats companion: B8G8R8A8_UNORM 0x0C0, R8G8B8A8_UNORM 0x0C7, R32_FLOAT 0x0D8, R32G32B32A32_FLOAT 0x000.
  CHECK(fmt::kB8g8r8a8Unorm == 0x0C0 && fmt::kR8g8b8a8Unorm == 0x0C7 && fmt::kR32Float == 0x0D8 && fmt::kR32g32b32a32Float == 0x000);
}

void test_pack_unsigned() {
  std::vector<uint32_t> d(9, 0);
  Gen8Pack p(view(d));
  p.set(pkt::c3dstate_vs::kBindingTableEntryCount, 0xAB).set(pkt::c3dstate_vs::kMaximumNumberOfThreads, 0x1FF).set(pkt::c3dstate_vs::kEnable, 1);
  CHECK(p.ok());
  CHECK(d[3] == (0xABu << 18) && d[7] == ((0x1FFu << 23) | 1u));
  CHECK(gen8_field(cview(d), pkt::c3dstate_vs::kBindingTableEntryCount) == 0xAB);
  CHECK(gen8_field(cview(d), pkt::c3dstate_vs::kMaximumNumberOfThreads) == 0x1FF);
  // Too wide: refused, the view unchanged, and every later set() ignored.
  std::vector<uint32_t> before = d;
  Gen8Pack q(view(d));
  q.set(pkt::c3dstate_vs::kVertexUrbEntryReadLength, 64);   // six bits
  CHECK(!q.ok() && d == before);
  q.set(pkt::c3dstate_vs::kEnable, 0);
  CHECK(!q.ok() && d == before);
  // Bits next to the field are kept.
  std::vector<uint32_t> full(9, 0xFFFFFFFFu);
  Gen8Pack r(view(full));
  r.set(pkt::c3dstate_vs::kBindingTableEntryCount, 0);
  CHECK(r.ok() && full[3] == ~(0xFFu << 18) && full[2] == 0xFFFFFFFFu && full[4] == 0xFFFFFFFFu);
}

void test_pack_address() {
  // The kernel start pointer: DW1 31:6 and DW2 (bits 63:32).
  std::vector<uint32_t> d(9, 0);
  Gen8Pack p(view(d));
  p.set_address(pkt::c3dstate_vs::kKernelStartPointer, 0x123456789ABC0ull);
  CHECK(p.ok() && d[1] == 0x6789ABC0u && d[2] == 0x12345u);
  CHECK(gen8_field_address(cview(d), pkt::c3dstate_vs::kKernelStartPointer) == 0x123456789ABC0ull);
  // Misaligned: bits below 6 are another field's.
  Gen8Pack q(view(d));
  q.set_address(pkt::c3dstate_vs::kKernelStartPointer, 0x1001);
  CHECK(!q.ok() && d[1] == 0x6789ABC0u);
  // A canonical address above bit 47 keeps its sign extension in a field that reaches bit 63.
  std::vector<uint32_t> s(16, 0);
  Gen8Pack r(view(s));
  r.set_address(pkt::render_surface_state::kSurfaceBaseAddress, 0xFFFF800000001000ull);
  CHECK(r.ok() && s[8] == 0x1000u && s[9] == 0xFFFF8000u);
  // An array element by base bit: the second vertex buffer's start address (VERTEX_BUFFER_STATE DW1-2, element at DW5).
  std::vector<uint32_t> vb(9, 0);
  Gen8Pack e(view(vb), pkt::c3dstate_vertex_buffers::kArray.first_dword * 32u + pkt::c3dstate_vertex_buffers::kArray.element_bits);
  e.set_address(pkt::vertex_buffer_state::kBufferStartingAddress, 0x2'0000'1000ull).set(pkt::vertex_buffer_state::kBufferPitch, 12);
  CHECK(e.ok() && vb[5] == 12u && vb[6] == 0x1000u && vb[7] == 2u && vb[1] == 0 && vb[2] == 0);
}

void test_pack_float_fixed_signed() {
  std::vector<uint32_t> d(16, 0);
  Gen8Pack p(view(d));
  p.set_float(pkt::sf_clip_viewport::kViewportMatrixElementM00, 32.0f);
  CHECK(p.ok() && d[0] == 0x42000000u);
  // u3.7 line width: 1.0 is 128; 2.5 is 320; 8.0 does not fit; a negative value never fits an unsigned field.
  std::vector<uint32_t> sf(4, 0);
  Gen8Pack a(view(sf));
  a.set_fixed(pkt::c3dstate_sf::kLineWidth, 1.0f);
  CHECK(a.ok() && sf[2] == (128u << 18));
  Gen8Pack b(view(sf));
  b.set_fixed(pkt::c3dstate_sf::kLineWidth, 2.5f);
  CHECK(b.ok() && gen8_field(ArrayView<const uint32_t>(sf.data(), 4), pkt::c3dstate_sf::kLineWidth) == 320);
  Gen8Pack c(view(sf));
  c.set_fixed(pkt::c3dstate_sf::kLineWidth, 8.0f);
  CHECK(!c.ok());
  Gen8Pack n(view(sf));
  n.set_fixed(pkt::c3dstate_sf::kLineWidth, -1.0f);
  CHECK(!n.ok());
  // A signed field: the drawing rectangle origin (DW3 15:0 and 31:16, int).
  std::vector<uint32_t> r(4, 0);
  Gen8Pack s(view(r));
  s.set_signed(pkt::c3dstate_drawing_rectangle::kDrawingRectangleOriginX, -2).set_signed(pkt::c3dstate_drawing_rectangle::kDrawingRectangleOriginY, 5);
  CHECK(s.ok() && r[3] == ((5u << 16) | 0xFFFEu));
  CHECK(gen8_field_signed(ArrayView<const uint32_t>(r.data(), 4), pkt::c3dstate_drawing_rectangle::kDrawingRectangleOriginX) == -2);
  Gen8Pack t(view(r));
  t.set_signed(pkt::c3dstate_drawing_rectangle::kDrawingRectangleOriginX, 40000);
  CHECK(!t.ok());
}

void test_outside_view() {
  // A field past the end of the view: refused, and gen8_field reads 0.
  std::vector<uint32_t> d(3, 0x55555555u);
  Gen8Pack p(view(d));
  p.set(pkt::c3dstate_vs::kEnable, 1);
  CHECK(!p.ok() && d[0] == 0x55555555u && d[2] == 0x55555555u);
  CHECK(gen8_field(cview(d), pkt::c3dstate_vs::kEnable) == 0);
  // A field straddling the end.
  std::vector<uint32_t> e(2, 0);
  Gen8Pack q(view(e));
  q.set_address(pkt::c3dstate_vs::kKernelStartPointer, 0x40);
  CHECK(!q.ok() && e[1] == 0);
  // An empty view.
  Gen8Pack z{ArrayView<uint32_t>()};
  z.set(pkt::c3dstate_vs::kEnable, 0);
  CHECK(!z.ok());
}

void test_formats() {
  uint32_t found = 0;
  for (const fmt::FormatInfo& f : fmt::kFormats) {
    if (f.value == fmt::kB8g8r8a8Unorm) {
      ++found;
      CHECK((f.caps & fmt::kCapRt) != 0 && (f.caps & fmt::kCapSmp) != 0);
    }
    if (f.value == fmt::kR32g32b32a32Float) {
      ++found;
      CHECK((f.caps & fmt::kCapVb) != 0);
    }
  }
  CHECK(found == 2);
}

}  // namespace

int main() {
  test_positions();
  test_pack_unsigned();
  test_pack_address();
  test_pack_float_fixed_signed();
  test_outside_view();
  test_formats();
  if (g_failed) {
    printf("IntelGen8PackTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8PackTest: all passed\n");
  return 0;
}
