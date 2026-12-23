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

// Vc4V3dControlList and the rendering control list of section 10.4 (Vc4V3dRenderList): the byte encoding of every packet the writer emits, worked
// out by hand from VideoCoreIV.Packets.md; the field accessors; every argument the writer refuses; memory running out at every allocation; and the
// rendering lists of the cases 10.4 names (clear-only with the dummy tile, binned tiles with the semaphore and the sub-list branches, colour and
// Z/stencil reads with the store between them, the full-resolution MSAA stores with their disable-clear and end-of-frame rules, full-resolution
// reads, the fixed tile orders), each compared packet by packet with the sequence written out in the test from the document.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRenderList.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> bytes_of(const Vc4V3dControlList& list) { return std::vector<uint8_t>(list.bytes().begin(), list.bytes().end()); }

bool same(const Vc4V3dControlList& list, std::vector<uint8_t> expected) { return list.ok() && bytes_of(list) == expected; }

void encodings() {
  drivertest::DmaArena arena;
  Vc4V3dControlList l(arena);
  l.halt();
  l.nop();
  l.flush();
  l.flush_all();
  l.start_tile_binning();
  l.increment_semaphore();
  l.wait_on_semaphore();
  l.return_from_sub_list();
  l.store_ms_tile_buffer();
  l.store_ms_tile_buffer_and_eof();
  CHECK(same(l, {0, 1, 4, 5, 6, 7, 8, 18, 24, 25}));

  l.clear();
  l.branch(0x12345678);
  l.branch_to_sub_list(0xC0001020);
  CHECK(same(l, {16, 0x78, 0x56, 0x34, 0x12, 17, 0x20, 0x10, 0x00, 0xC0}));

  l.clear();
  l.store_full_res(0x2000, kFullResEof | kFullResDisableZStencil);
  l.load_full_res(0x40, kFullResDisableColor);
  CHECK(same(l, {26, 0x0A, 0x20, 0, 0, 27, 0x41, 0, 0, 0}));

  l.clear();
  // Buffer colour (1), format T (1 << 4), pixel format bgr565 dithered (1 << 8), disable Z/stencil clear (bit 14); the address word: address
  // bits 31:4 and EOF in bit 3.
  l.store_general(0x4111, 0x00010000, kGeneralEof);
  l.load_general(0x0022, 0xC0000040, 0x2);
  CHECK(same(l, {28, 0x11, 0x41, 0x08, 0x00, 0x01, 0x00, 29, 0x22, 0x00, 0x42, 0x00, 0x00, 0xC0}));

  l.clear();
  l.indexed_primitive(packet::kPrimitiveTriangles, 1, 6, 0xC0001000, 5);
  l.array_primitive(packet::kPrimitiveTriangleStrip, 3, 7);
  CHECK(same(l, {32, 0x14, 6, 0, 0, 0, 0x00, 0x10, 0x00, 0xC0, 5, 0, 0, 0, 33, 0x05, 3, 0, 0, 0, 7, 0, 0, 0}));

  l.clear();
  l.primitive_list_format(1, 2);
  l.gl_shader_state(0xC0002000 | 8 | 2);
  l.configuration_bits(0x03A003);
  l.flat_shade_flags(0x80000001);
  CHECK(same(l, {56, 0x12, 64, 0x0A, 0x20, 0x00, 0xC0, 96, 0x03, 0xA0, 0x03, 97, 0x01, 0, 0, 0x80}));

  l.clear();
  l.point_size(0x3e000000);
  l.line_width(0x3f800000);
  l.rht_x_boundary(0xBEEF);
  l.depth_offset(0x3f80, 0x4000);
  CHECK(same(l, {98, 0, 0, 0, 0x3e, 99, 0, 0, 0x80, 0x3f, 100, 0xEF, 0xBE, 101, 0x80, 0x3f, 0x00, 0x40}));

  l.clear();
  l.clip_window(1, 2, 3, 4);
  l.viewport_offset(0x1234, 0x5678);
  l.z_clipping(0x11111111, 0x22222222);
  l.clipper_xy_scaling(0x44a00000, 0x44700000);
  l.clipper_z_scaling(0x3f000000, 0x3f000001);
  CHECK(same(l, {102, 1, 0, 2, 0, 3, 0, 4, 0, 103, 0x34, 0x12, 0x78, 0x56, 104, 0x11, 0x11, 0x11, 0x11, 0x22, 0x22, 0x22, 0x22,
                 105, 0, 0, 0xa0, 0x44, 0, 0, 0x70, 0x44, 106, 0, 0, 0, 0x3f, 1, 0, 0, 0x3f}));

  l.clear();
  l.tile_binning_mode_config(0xC0100000, 0x7C000, 0xC00F0000, 5, 6, kBinAutoInitTsda | kBinInitialBlock32 | kBinBlock128 | kBinMsaa4x);
  CHECK(same(l, {112, 0x00, 0x00, 0x10, 0xC0, 0x00, 0xC0, 0x07, 0x00, 0x00, 0x00, 0x0F, 0xC0, 5, 6, 0x45}));

  l.clear();
  l.tile_rendering_mode_config(0xC0000000, 640, 480, (kRenderColorRgba8888 << kRenderColorFormatShift) | (1u << kRenderMemoryFormatShift));
  l.clear_colors(0x1122334455667788ull, 0xABCDEF, 0x12, 0x34);
  l.tile_coordinates(3, 5);
  l.gem_handles(1, 2);
  CHECK(same(l, {113, 0, 0, 0, 0xC0, 0x80, 0x02, 0xE0, 0x01, 0x44, 0x00, 114, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xEF, 0xCD,
                 0xAB, 0x12, 0x34, 115, 3, 5, 254, 1, 0, 0, 0, 2, 0, 0, 0}));

  // The generic form: any packet with exactly its payload.
  l.clear();
  const uint8_t payload[] = {9, 8};
  l.packet(packet::kTileCoordinates, ConstByteView(payload));
  CHECK(same(l, {115, 9, 8}));

  // patch32 rewrites an address written earlier.
  l.clear();
  l.branch(0);
  CHECK(l.patch32(1, 0xDEADBEE0));
  CHECK(same(l, {16, 0xE0, 0xBE, 0xAD, 0xDE}));
  CHECK(!l.patch32(2, 1));   // past the end
}

void refusals() {
  drivertest::DmaArena arena;
  auto refused = [&](auto&& emit) {
    Vc4V3dControlList l(arena);
    l.nop();
    emit(l);
    const bool failed = !l.ok();
    l.nop();   // nothing is appended after a failure
    return failed && !l.ok() && l.size() <= 1 + 16;
  };
  CHECK(refused([](Vc4V3dControlList& l) { l.store_full_res(0x2001, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.store_full_res(0x2000, 0x10); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.load_full_res(0x2000, kFullResDisableClear); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.store_general(0, 0x8, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.load_general(0, 0x10, kGeneralEof); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.load_general(kGeneralDisableColorClear, 0x10, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.indexed_primitive(7, 0, 1, 0, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.indexed_primitive(4, 2, 1, 0, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.array_primitive(9, 1, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.primitive_list_format(16, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.configuration_bits(1u << 24); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.clear_colors(0, 1u << 24, 0, 0); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.tile_rendering_mode_config(0, 1, 1, 1u << 13); }));
  CHECK(refused([](Vc4V3dControlList& l) { l.packet(2, ConstByteView()); }));   // no such packet
  CHECK(refused([](Vc4V3dControlList& l) {
    const uint8_t one[] = {1};
    l.packet(packet::kBranch, ConstByteView(one));   // payload too short
  }));
  {
    Vc4V3dControlList l(arena);
    l.halt();
    l.store_full_res(1, 0);
    CHECK(!l.ok());
    CHECK(l.size() == 1);
    CHECK(!l.patch32(0, 0));
    l.clear();
    CHECK(l.ok() && l.size() == 0);
  }
  // Memory running out: the writer fails and stays failed.
  {
    Vc4V3dControlList l(arena);
    arena.fail_after(0);
    l.nop();
    CHECK(!l.ok());
    arena.clear_failures();
    l.nop();
    CHECK(!l.ok());
    CHECK(arena.live_heap_allocations() == 0);
  }
}

void fields() {
  uint8_t payload[13] = {};
  CHECK(packet_field_set(ByteView(payload), packet::kGlIndexedPrimitive_AddressOfIndicesList, 0xC0FFEE00));
  CHECK(packet_field_set(ByteView(payload), packet::kGlIndexedPrimitive_IndexType, 1));
  CHECK(payload[0] == 0x10 && payload[5] == 0x00 && payload[6] == 0xEE && payload[7] == 0xFF && payload[8] == 0xC0);
  bool ok = true;
  CHECK(packet_field_get(ConstByteView(payload), packet::kGlIndexedPrimitive_AddressOfIndicesList, &ok) == 0xC0FFEE00 && ok);
  CHECK(packet_field_get(ConstByteView(payload), packet::kGlIndexedPrimitive_IndexType, &ok) == 1 && ok);
  // A field across a byte boundary, not on one: the store's address (payload bits 47:20).
  uint8_t store[6] = {};
  CHECK(packet_field_set(ByteView(store), packet::kStoreTileBufferGeneral_MemoryBaseAddressOfFrameTileDumpBuffer, 0x0ABCDEF1));
  CHECK(store[2] == 0x10 && store[3] == 0xEF && store[4] == 0xCD && store[5] == 0xAB);
  CHECK(packet_field_get(ConstByteView(store), packet::kStoreTileBufferGeneral_MemoryBaseAddressOfFrameTileDumpBuffer, &ok) == 0x0ABCDEF1 && ok);
  // The 64-bit clear colour.
  uint8_t clear[13] = {};
  CHECK(packet_field_set(ByteView(clear), packet::kClearColors_ClearColor, 0xFEDCBA9876543210ull));
  CHECK(packet_field_get(ConstByteView(clear), packet::kClearColors_ClearColor, &ok) == 0xFEDCBA9876543210ull && ok);
  // Too wide a value, a field outside the payload.
  CHECK(!packet_field_set(ByteView(payload), packet::kGlIndexedPrimitive_IndexType, 16));
  CHECK(!packet_field_set(ByteView(payload).first(8), packet::kGlIndexedPrimitive_MaximumIndex, 1));
  CHECK(packet_field_get(ConstByteView(payload).first(8), packet::kGlIndexedPrimitive_MaximumIndex, &ok) == 0 && !ok);
  CHECK(packet_length(packet::kTileBinningModeConfig) == 16 && packet_length(2) == 0);
}

// ---- The rendering control list ----

RenderFrame raster_frame(uint16_t width, uint16_t height) {
  RenderFrame f;
  f.width = width;
  f.height = height;
  f.max_x_tile = static_cast<uint8_t>((width + 63) / 64 - 1);
  f.max_y_tile = static_cast<uint8_t>((height + 63) / 64 - 1);
  f.mode_flags = kRenderColorRgba8888 << kRenderColorFormatShift;
  f.color_write = true;
  f.color_write_address = 0xC0100000;
  return f;
}

bool built(const RenderFrame& frame, const Vc4V3dControlList& expected) {
  drivertest::DmaArena arena;
  Vc4V3dControlList list(arena);
  if (build_render_list(frame, list) != RenderListError::None) return false;
  if (bytes_of(list) != bytes_of(expected)) {
    printf("  got %zu bytes, expected %zu\n", static_cast<size_t>(list.size()), static_cast<size_t>(expected.size()));
    return false;
  }
  return expected.ok();
}

void clear_only() {
  drivertest::DmaArena arena;
  RenderFrame f = raster_frame(128, 64);
  f.clear = true;
  f.clear_color[0] = f.clear_color[1] = 0xFF336699;
  f.clear_z = 0xFFFFFF;
  f.clear_s = 0x80;
  Vc4V3dControlList e(arena);
  e.clear_colors(0xFF336699FF336699ull, 0xFFFFFF, 0, 0x80);
  e.tile_coordinates(0, 0);
  e.store_general(0, 0, 0);   // the dummy tile
  e.tile_rendering_mode_config(0xC0100000, 128, 64, kRenderColorRgba8888 << kRenderColorFormatShift);
  e.tile_coordinates(0, 0);
  e.store_ms_tile_buffer();
  e.tile_coordinates(1, 0);
  e.store_ms_tile_buffer_and_eof();
  CHECK(built(f, e));

  // Without a clear: no clear colours and no dummy tile.
  f.clear = false;
  Vc4V3dControlList e2(arena);
  e2.tile_rendering_mode_config(0xC0100000, 128, 64, kRenderColorRgba8888 << kRenderColorFormatShift);
  e2.tile_coordinates(0, 0);
  e2.store_ms_tile_buffer();
  e2.tile_coordinates(1, 0);
  e2.store_ms_tile_buffer_and_eof();
  CHECK(built(f, e2));
}

void binned_with_reads() {
  drivertest::DmaArena arena;
  RenderFrame f = raster_frame(64, 128);
  f.has_bin = true;
  f.tile_alloc_base = 0xC0201000;
  f.bin_tiles_x = 3;   // the binned area is wider than the rendered tile range
  f.color_read = {true, 0xC0300000, kGeneralBufferColor | (1u << 4), false};
  f.zs_read = {true, 0xC0400000, kGeneralBufferZStencil, false};
  f.zs_write = {true, 0xC0500000, kGeneralBufferZStencil, false};
  Vc4V3dControlList e(arena);
  e.tile_rendering_mode_config(0xC0100000, 64, 128, kRenderColorRgba8888 << kRenderColorFormatShift);
  for (uint8_t y = 0; y < 2; ++y) {
    const bool last = y == 1;
    e.load_general(kGeneralBufferColor | (1u << 4), 0xC0300000, 0);
    e.tile_coordinates(0, y);
    e.store_general(kGeneralDisableColorClear | kGeneralDisableZStencilClear | kGeneralDisableVgMaskClear, 0, 0);
    e.load_general(kGeneralBufferZStencil, 0xC0400000, 0);
    e.tile_coordinates(0, y);
    if (y == 0) e.wait_on_semaphore();
    e.branch_to_sub_list(0xC0201000 + (y * 3u + 0) * 32u);
    e.store_general(kGeneralBufferZStencil | kGeneralDisableColorClear, 0xC0500000, 0);   // the colour store follows: no EOF here
    e.tile_coordinates(0, y);
    if (last)
      e.store_ms_tile_buffer_and_eof();
    else
      e.store_ms_tile_buffer();
  }
  CHECK(built(f, e));

  // Z/stencil write alone: it carries the EOF, and its colour clear is not disabled.
  RenderFrame g = f;
  g.color_write = false;
  g.color_read.present = false;
  g.zs_read.present = false;
  Vc4V3dControlList e2(arena);
  e2.tile_rendering_mode_config(0, 64, 128, kRenderColorRgba8888 << kRenderColorFormatShift);
  for (uint8_t y = 0; y < 2; ++y) {
    e2.tile_coordinates(0, y);
    if (y == 0) e2.wait_on_semaphore();
    e2.branch_to_sub_list(0xC0201000 + y * 3u * 32u);
    e2.store_general(kGeneralBufferZStencil, 0xC0500000, y == 1 ? kGeneralEof : 0u);
  }
  CHECK(built(g, e2));
}

void msaa_stores() {
  drivertest::DmaArena arena;
  RenderFrame f;
  f.width = 64;
  f.height = 32;
  f.max_x_tile = 1;   // 32x32 tiles
  f.mode_flags = kRenderMsaa4x | (1u << kRenderDecimateShift) | (kRenderColorRgba8888 << kRenderColorFormatShift);
  f.msaa_color_write = {true, 0xC1000000, 0, false};
  f.msaa_zs_write = {true, 0xC2000000, 0, false};
  Vc4V3dControlList e(arena);
  e.tile_rendering_mode_config(0, 64, 32, f.mode_flags);
  for (uint8_t x = 0; x < 2; ++x) {
    const bool last = x == 1;
    e.tile_coordinates(x, 0);
    e.store_full_res(0xC1000000 + 16384u * x, kFullResDisableZStencil | kFullResDisableClear);   // a store follows
    e.tile_coordinates(x, 0);
    e.store_full_res(0xC2000000 + 16384u * x, kFullResDisableColor | (last ? kFullResEof : 0u));
  }
  CHECK(built(f, e));

  // MSAA colour alone takes the EOF on the last tile; with a resolved colour store after it, it keeps its data (disable clear) instead.
  RenderFrame g = f;
  g.msaa_zs_write.present = false;
  Vc4V3dControlList e2(arena);
  e2.tile_rendering_mode_config(0, 64, 32, f.mode_flags);
  e2.tile_coordinates(0, 0);
  e2.store_full_res(0xC1000000, kFullResDisableZStencil);
  e2.tile_coordinates(1, 0);
  e2.store_full_res(0xC1004000, kFullResDisableZStencil | kFullResEof);
  CHECK(built(g, e2));

  g.color_write = true;
  g.color_write_address = 0xC3000000;
  Vc4V3dControlList e3(arena);
  e3.tile_rendering_mode_config(0xC3000000, 64, 32, f.mode_flags);
  for (uint8_t x = 0; x < 2; ++x) {
    e3.tile_coordinates(x, 0);
    e3.store_full_res(0xC1000000 + 16384u * x, kFullResDisableZStencil | kFullResDisableClear);
    e3.tile_coordinates(x, 0);
    if (x == 1)
      e3.store_ms_tile_buffer_and_eof();
    else
      e3.store_ms_tile_buffer();
  }
  CHECK(built(g, e3));

  // Full-resolution reads: one 16 KiB image per tile, colour then Z/stencil, each with the other disabled.
  RenderFrame h = g;
  h.msaa_color_write.present = false;
  h.color_read = {true, 0xC4000000, 0, true};
  h.zs_read = {true, 0xC5000000, 0, true};
  Vc4V3dControlList e4(arena);
  e4.tile_rendering_mode_config(0xC3000000, 64, 32, f.mode_flags);
  for (uint8_t x = 0; x < 2; ++x) {
    e4.load_full_res(0xC4000000 + 16384u * x, kFullResDisableZStencil);
    e4.tile_coordinates(x, 0);
    e4.store_general(kGeneralDisableColorClear | kGeneralDisableZStencilClear | kGeneralDisableVgMaskClear, 0, 0);
    e4.load_full_res(0xC5000000 + 16384u * x, kFullResDisableColor);
    e4.tile_coordinates(x, 0);
    if (x == 1)
      e4.store_ms_tile_buffer_and_eof();
    else
      e4.store_ms_tile_buffer();
  }
  CHECK(built(h, e4));
  // The tile address of a full-resolution image counts tiles of 32 pixels across the frame's width.
  CHECK(full_res_tile_address(0x1000, 100, 2, 3).value_or(0) == 0x1000 + 16384u * (4 * 3 + 2));
  CHECK(!full_res_tile_address(0xFFFFF000, 64, 1, 0).has_value());
}

void tile_orders() {
  drivertest::DmaArena arena;
  RenderFrame f = raster_frame(128, 128);
  auto order = [&](const RenderFrame& frame) {
    Vc4V3dControlList l(arena);
    std::vector<std::pair<int, int>> tiles;
    if (build_render_list(frame, l) != RenderListError::None) return tiles;
    const std::vector<uint8_t> b = bytes_of(l);
    for (size_t i = 0; i < b.size(); i += packet_length(b[i]))
      if (b[i] == packet::kTileCoordinates) tiles.emplace_back(b[i + 1], b[i + 2]);
    return tiles;
  };
  using Order = std::vector<std::pair<int, int>>;
  CHECK(order(f) == Order({{0, 0}, {1, 0}, {0, 1}, {1, 1}}));
  f.increasing_x = false;
  f.increasing_y = false;
  CHECK(order(f) == Order({{0, 0}, {1, 0}, {0, 1}, {1, 1}}));   // the flags count only with a fixed order
  f.fixed_order = true;
  CHECK(order(f) == Order({{1, 1}, {0, 1}, {1, 0}, {0, 0}}));
  f.increasing_y = true;
  CHECK(order(f) == Order({{1, 0}, {0, 0}, {1, 1}, {0, 1}}));
  f.increasing_x = true;
  f.increasing_y = false;
  CHECK(order(f) == Order({{0, 1}, {1, 1}, {0, 0}, {1, 0}}));
  // The end of frame is on the last tile of the walk, whichever it is.
  Vc4V3dControlList l(arena);
  CHECK(build_render_list(f, l) == RenderListError::None);
  const std::vector<uint8_t> b = bytes_of(l);
  CHECK(b.size() >= 4 && b[b.size() - 1] == packet::kStoreMsTileBufferAndEof && b[b.size() - 4] == packet::kTileCoordinates &&
        b[b.size() - 3] == 1 && b[b.size() - 2] == 0);
  // A sub-range of tiles.
  RenderFrame s = raster_frame(256, 256);
  s.min_x_tile = 1;
  s.min_y_tile = 2;
  s.max_x_tile = 2;
  s.max_y_tile = 2;
  CHECK(order(s) == Order({{1, 2}, {2, 2}}));
}

void list_refusals() {
  drivertest::DmaArena arena;
  auto error_of = [&](const RenderFrame& frame) {
    Vc4V3dControlList l(arena);
    return build_render_list(frame, l);
  };
  RenderFrame f = raster_frame(64, 64);
  f.color_write = false;
  CHECK(error_of(f) == RenderListError::NoStore);
  f = raster_frame(128, 64);
  f.min_x_tile = 2;
  CHECK(error_of(f) == RenderListError::BadTileRange);
  f = raster_frame(64, 64);
  f.has_bin = true;
  CHECK(error_of(f) == RenderListError::BadTileRange);   // no binned width
  f.bin_tiles_x = 1;
  f.tile_alloc_base = 0xFFFFFFF0;
  f.max_x_tile = 1;
  f.width = 128;
  CHECK(error_of(f) == RenderListError::BadAddress);     // the last tile's list address overflows
  f = raster_frame(64, 64);
  f.color_write_address = 0xC0000008;
  CHECK(error_of(f) == RenderListError::BadAddress);
  f = raster_frame(64, 64);
  f.zs_write = {true, 0xC0000004, kGeneralBufferZStencil, false};
  CHECK(error_of(f) == RenderListError::BadAddress);
  f = raster_frame(64, 64);
  f.zs_write = {true, 0xC0000000, kGeneralBufferZStencil, true};
  CHECK(error_of(f) == RenderListError::BadAddress);     // a full-resolution Z/stencil write
  f = raster_frame(64, 64);
  f.msaa_color_write = {true, 0xFFFFC000, 0, false};
  f.max_x_tile = 1;
  f.width = 64;
  CHECK(error_of(f) == RenderListError::BadAddress);     // the second tile's image would pass 4 GiB
  f = raster_frame(64, 64);
  f.color_read = {true, 0xFFFFC000, 0, true};
  f.max_y_tile = 1;
  f.height = 128;
  CHECK(error_of(f) == RenderListError::BadAddress);
  CHECK(render_list_error_name(RenderListError::NoStore)[0] != 'u');
}

void list_out_of_memory() {
  drivertest::DmaArena arena;
  RenderFrame f = raster_frame(1024, 1024);   // 256 tiles: the list grows past the first block
  f.clear = true;
  f.zs_write = {true, 0xC0800000, kGeneralBufferZStencil, false};
  const uint64_t before = arena.live_heap_allocations();
  bool succeeded = false;
  for (uint32_t n = 0; n < 32 && !succeeded; ++n) {
    {
      Vc4V3dControlList l(arena);
      arena.fail_after(n);
      const RenderListError error = build_render_list(f, l);
      arena.clear_failures();
      CHECK(error == RenderListError::None || error == RenderListError::OutOfMemory);
      succeeded = error == RenderListError::None;
      if (succeeded) CHECK(l.size() > 1024);
    }
    CHECK(arena.live_heap_allocations() == before);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  encodings();
  refusals();
  fields();
  clear_only();
  binned_with_reads();
  msaa_stores();
  tile_orders();
  list_refusals();
  list_out_of_memory();
  if (g_failed) {
    printf("Vc4V3dControlListTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dControlListTest: all passed\n");
  return 0;
}
