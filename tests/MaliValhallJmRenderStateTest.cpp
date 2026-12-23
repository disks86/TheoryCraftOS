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

// Render-pass state (MaliValhallJm.md 10.5, 11.7 to 11.9): the tiler heap and context with the hierarchy-mask rule worked through by hand, the
// tile-size rule of 11.8 with its budgets, the sample-position buffer, clear colours in the tile-buffer layouts, the framebuffer descriptor field by
// field against the Descriptors companion and its refusals, the fragment job, the blend equation mapping case by case, and fragment-only clears
// run on the device model, which walks the tagged framebuffer pointer to the render targets and writes the clear values into the images.
#include <stdio.h>
#include <string.h>
#include "FakeMaliValhallJmBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTiler.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeMaliValhallJmBoard;
using drivertest::FakeMaliValhallJmGpu;
using hardware::driver::DmaBuffer;
using hardware::driver::FenceStatus;
using formats::PixelFormat;
using state::StateError;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

constexpr uint64_t MiB = uint64_t{1} << 20;

uint64_t get(const uint8_t* record, uint32_t bytes, const desc::DescriptorField& field) { return *pack::get_raw(ConstByteView(record, bytes), field); }
uint64_t getv(const uint8_t* record, uint32_t bytes, const desc::DescriptorField& field) { return *pack::get(ConstByteView(record, bytes), field); }

const ModelInfo& g57() { return *identify(0x90010000u)->model; }

// --- Tiler (11.9)

void test_tiler_heap() {
  uint8_t out[32];
  memset(out, 0xEE, sizeof(out));
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0x10'0000'0000ull, 5000) == StateError::None);
  CHECK(get(out, 32, desc::TilerHeap::kType) == desc::DescriptorType::kBuffer);
  CHECK(get(out, 32, desc::TilerHeap::kBufferType) == desc::BufferType::kTilerHeap);
  CHECK(get(out, 32, desc::TilerHeap::kChunkSize) == desc::ChunkSize::kN2MiB);
  CHECK(get(out, 32, desc::TilerHeap::kPartitioning) == desc::ChunkPartition::kDynamic);
  CHECK(get(out, 32, desc::TilerHeap::kSize) == 8192);   // rounded up to 4 KiB
  CHECK(get(out, 32, desc::TilerHeap::kBase) == 0x10'0000'0000ull && get(out, 32, desc::TilerHeap::kBottom) == 0x10'0000'0000ull);
  CHECK(get(out, 32, desc::TilerHeap::kTop) == 0x10'0000'0000ull + 8192);
  CHECK((out[1] >> 4) == 0 && out[4 + 0] == 0x00 && out[5] == 0x20);   // bits 12..31 of word 0 cleared; size 0x2000 little-endian
  uint8_t keep[32];
  memcpy(keep, out, 32);
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0, 4096) == StateError::BadArguments);
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0x1000, 0) == StateError::BadArguments);
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0x1800, 4096) == StateError::Misaligned);
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0x1000, 0xFFFFF001ull) == StateError::Overflow);
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0xFFFF'FFFF'FFFF'F000ull, 0x2000) == StateError::Overflow);
  CHECK(state::write_tiler_heap(ByteView(out, 31), 0x1000, 4096) == StateError::NoSpace);
  CHECK(memcmp(keep, out, 32) == 0);   // nothing written by a refusal
  CHECK(state::write_tiler_heap(ByteView(out, 32), 0x1000, 0xFFFFF000ull) == StateError::None);
}

void test_hierarchy_mask() {
  // Bins of 1920 x 1080: 120 x 68, 60 x 34, 30 x 17, 15 x 9, 8 x 5, 4 x 3, 2 x 2, 1 x 1.
  CHECK(*state::bin_pointer_bytes(0x1, 1920, 1080) == 8160 * 8);
  CHECK(*state::bin_pointer_bytes(0x3, 1920, 1080) == (8160 + 2040) * 8);
  CHECK(*state::bin_pointer_bytes(0xFF, 1920, 1080) == 10904 * 8);   // 10902 rounded up to 8
  CHECK(*state::bin_pointer_bytes(0x1000, 1, 1) == 8 * 8);             // one bin, padded to 8 entries
  CHECK(!state::bin_pointer_bytes(1, 0, 10) && !state::bin_pointer_bytes(1, 65537, 10));
  // Eight levels: the low eight bits; 120 tiles need 7 bits, so no shift.
  CHECK(*state::hierarchy_mask(8, 1920, 1080, state::kDefaultTilerHeapBytes) == 0xFF);
  // Fewer levels use the fixed table, with L taken as 8.
  CHECK(*state::hierarchy_mask(1, 64, 64, state::kDefaultTilerHeapBytes) == 0x80);
  CHECK(*state::hierarchy_mask(4, 1920, 1080, state::kDefaultTilerHeapBytes) == 0xAA);
  CHECK(*state::hierarchy_mask(7, 1920, 1080, state::kDefaultTilerHeapBytes) == 0xFE);
  // 4096 pixels: 256 tiles need 9 bits > 8, so the mask moves up one level.
  CHECK(*state::hierarchy_mask(4, 4096, 16, state::kDefaultTilerHeapBytes) == 0x154);
  CHECK(*state::hierarchy_mask(12, 65536, 65536, uint64_t{1} << 40) == 0x1FFE);
  CHECK(*state::hierarchy_mask(13, 16, 16, state::kDefaultTilerHeapBytes) == 0x1FFF);
  CHECK(*state::hierarchy_mask(15, 16, 16, state::kDefaultTilerHeapBytes) == 0x1FFF);   // clamped to the 13-bit field
  // A heap smaller than the bins: the finest level goes first (87232 bytes do not fit 70000, 21952 do).
  CHECK(*state::hierarchy_mask(8, 1920, 1080, 70000) == 0xFE);
  CHECK(*state::hierarchy_mask(8, 1920, 1080, 87232) == 0xFE);   // "not below the heap": equal also drops
  CHECK(*state::hierarchy_mask(8, 1920, 1080, 87233) == 0xFF);
  CHECK(!state::hierarchy_mask(8, 1920, 1080, 8));                // no level fits
  CHECK(!state::hierarchy_mask(0, 64, 64, state::kDefaultTilerHeapBytes));
  CHECK(!state::hierarchy_mask(8, 0, 64, state::kDefaultTilerHeapBytes));
  CHECK(*state::sample_pattern_for(1) == desc::SamplePattern::kSingleSampled && *state::sample_pattern_for(4) == desc::SamplePattern::kRotated4xGrid);
  CHECK(*state::sample_pattern_for(8) == desc::SamplePattern::kD3d8xGrid && *state::sample_pattern_for(16) == desc::SamplePattern::kD3d16xGrid);
  CHECK(!state::sample_pattern_for(2) && !state::sample_pattern_for(0) && !state::sample_pattern_for(32));
}

void test_tiler_context() {
  uint8_t out[192];
  memset(out, 0xEE, sizeof(out));
  state::TilerContextDesc context;
  context.heap = 0x8000'0020ull;
  context.hierarchy_mask = 0xFE;
  context.width = 1920;
  context.height = 1080;
  context.samples = 4;
  context.layers = 6;
  context.layer_offset = -3;
  CHECK(state::write_tiler_context(ByteView(out, 192), context) == StateError::None);
  CHECK(get(out, 192, desc::TilerContext::kPolygonList) == 0);
  CHECK(get(out, 192, desc::TilerContext::kHierarchyMask) == 0xFE);
  CHECK(get(out, 192, desc::TilerContext::kSamplePattern) == desc::SamplePattern::kRotated4xGrid);
  CHECK(get(out, 192, desc::TilerContext::kFirstProvokingVertex) == 1);
  CHECK(get(out, 192, desc::TilerContext::kFbWidth) == 1919 && get(out, 192, desc::TilerContext::kFbHeight) == 1079);
  CHECK(get(out, 192, desc::TilerContext::kLayerCount) == 5 && get(out, 192, desc::TilerContext::kLayerOffset) == 0x1FD);
  CHECK(get(out, 192, desc::TilerContext::kHeap) == 0x8000'0020ull);
  bool zero = true;
  for (uint32_t i = 32; i < 192; ++i) zero &= out[i] == 0;   // weights and hardware state
  CHECK(zero);
  uint8_t keep[192];
  memcpy(keep, out, sizeof(out));
  state::TilerContextDesc bad = context;
  bad.heap = 0x8000'0010ull;
  CHECK(state::write_tiler_context(ByteView(out, 192), bad) == StateError::Misaligned);
  bad = context;
  bad.hierarchy_mask = 0x2000;
  CHECK(state::write_tiler_context(ByteView(out, 192), bad) == StateError::BadArguments);
  bad = context;
  bad.samples = 2;
  CHECK(state::write_tiler_context(ByteView(out, 192), bad) == StateError::BadArguments);
  bad = context;
  bad.layers = 257;
  CHECK(state::write_tiler_context(ByteView(out, 192), bad) == StateError::BadArguments);
  bad = context;
  bad.layer_offset = 256;
  CHECK(state::write_tiler_context(ByteView(out, 192), bad) == StateError::BadArguments);
  bad = context;
  bad.width = 65537;
  CHECK(state::write_tiler_context(ByteView(out, 192), bad) == StateError::BadArguments);
  CHECK(state::write_tiler_context(ByteView(out, 191), context) == StateError::NoSpace);
  CHECK(memcmp(keep, out, sizeof(out)) == 0);
}

// --- Tile size, sample positions, clear colours (11.8)

void test_tile_size() {
  const ModelInfo& model = g57();   // 16 KiB colour, 8 KiB depth: budgets 8 KiB and 4 KiB
  CHECK(*state::tile_buffer_bytes_per_pixel(PixelFormat::kR8G8B8A8_UNORM) == 4);
  CHECK(*state::tile_buffer_bytes_per_pixel(PixelFormat::kR5G6B5_UNORM) == 4);
  CHECK(*state::tile_buffer_bytes_per_pixel(PixelFormat::kR16G16B16A16_FLOAT) == 8);
  CHECK(*state::tile_buffer_bytes_per_pixel(PixelFormat::kR16_FLOAT) == 2);
  CHECK(*state::tile_buffer_bytes_per_pixel(PixelFormat::kR32G32B32A32_UINT) == 16);
  CHECK(!state::tile_buffer_bytes_per_pixel(PixelFormat::kZ16_UNORM));
  state::TileSizeRequest request;
  request.colour_bytes_per_pixel = 4;
  Optional<state::TileSize> tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 256 && tile->colour_buffer_allocation == 1024);   // 8192 >> 2 = 2048, clamped
  // Four RGBA16F targets at 4x: 128 bytes per pixel, 8192 >> 7 = 64 pixels.
  request.colour_bytes_per_pixel = 4 * 8 * 4;
  tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 64 && tile->colour_buffer_allocation == 8192);
  // The depth budget limits: 8 bytes x 16 samples = 128, 4096 >> 7 = 32 < 8192 >> 6 = 128.
  request.colour_bytes_per_pixel = 4 * 16;
  request.zs_bytes_per_pixel = 8 * 16;
  tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 32 && tile->colour_buffer_allocation == 2048);
  // Eight 16-byte targets at 4x: 512 bytes, 8192 >> 9 = 16 pixels.
  request.colour_bytes_per_pixel = 8 * 16 * 4;
  request.zs_bytes_per_pixel = 0;
  tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 16 && tile->colour_buffer_allocation == 8192);
  // 1024 bytes: 8 pixels, doubled to 16 (no pipelining); the allocation is the whole colour buffer.
  request.colour_bytes_per_pixel = 1024;
  tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 16 && tile->colour_buffer_allocation == 16384);
  // 2048 bytes: 4 pixels, doubled to 8: too small.
  request.colour_bytes_per_pixel = 2048;
  CHECK(!state::select_tile_size(model, request));
  // Downscaling doubles below 32 x 32: 24 bytes -> 8192 >> 5 = 256 < 1024 -> 512, clamped to 256.
  request.colour_bytes_per_pixel = 24;
  request.downscale = true;
  tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 256 && tile->colour_buffer_allocation == 6144);
  // Non-power-of-two bytes round the shift up: 12 bytes -> ceil(log2 12) = 4, 8192 >> 4 = 512 -> 256; allocation 12 x 256 = 3072.
  request.colour_bytes_per_pixel = 12;
  request.downscale = false;
  tile = state::select_tile_size(model, request);
  CHECK(tile && tile->pixels == 256 && tile->colour_buffer_allocation == 3072);
}

void test_sample_positions() {
  uint8_t buffer[state::kSamplePositionBufferBytes + 8];
  memset(buffer, 0xEE, sizeof(buffer));
  CHECK(state::write_sample_positions(ByteView(buffer, sizeof(buffer))) == StateError::None);
  ConstByteView view(buffer, sizeof(buffer));
  auto pair = [&](uint32_t pattern, uint32_t index) { return *pack::get_u32(view, 256ull * pattern + 4ull * index); };
  CHECK(pair(0, 0) == (128u | (128u << 16)));                          // single: the centre
  CHECK(pair(2, 0) == (96u | (32u << 16)));                            // rotated 4x sample 0: (-2, -6) -> (6 x 16, 2 x 16)
  CHECK(pair(2, 3) == (160u | (224u << 16)));                          // (2, 6)
  CHECK(pair(1, 1) == (192u | (64u << 16)));                           // ordered 4x (4, -4)
  CHECK(pair(3, 7) == (240u | (16u << 16)));                           // D3D 8x (7, -7)
  CHECK(pair(4, 12) == (0u | (128u << 16)));                           // D3D 16x (-8, 0)
  CHECK(pair(4, 15) == (16u | (0u << 16)));                            // (-7, -8)
  for (uint32_t p = 0; p < 5; ++p) CHECK(pair(p, 32) == (128u | (128u << 16)));   // the pixel origin
  CHECK(pair(2, 4) == 0 && pair(2, 31) == 0 && pair(2, 33) == 0 && pair(4, 63) == 0);
  CHECK(buffer[state::kSamplePositionBufferBytes] == 0xEE);           // nothing beyond the buffer
  CHECK(state::write_sample_positions(ByteView(buffer, 1279)) == StateError::NoSpace);
  CHECK(*state::sample_locations(0x10000, 1) == 0x10000 && *state::sample_locations(0x10000, 4) == 0x10200);
  CHECK(*state::sample_locations(0x10000, 16) == 0x10400);
  CHECK(!state::sample_locations(0x10000, 2) && !state::sample_locations(0, 1));
}

void test_clear_colours() {
  uint32_t words[4] = {};
  const uint8_t one[1] = {0xAB};
  CHECK(state::pack_clear_raw(ConstByteView(one, 1), words) == StateError::None);
  CHECK(words[0] == 0xABABABABu && words[3] == 0xABABABABu);
  const uint8_t two[2] = {0x34, 0x12};
  CHECK(state::pack_clear_raw(ConstByteView(two, 2), words) == StateError::None && words[0] == 0x12341234u && words[2] == 0x12341234u);
  const uint8_t three[3] = {1, 2, 3};
  CHECK(state::pack_clear_raw(ConstByteView(three, 3), words) == StateError::None && words[0] == 0x00030201u && words[3] == 0x00030201u);
  const uint8_t six[6] = {1, 2, 3, 4, 5, 6};
  CHECK(state::pack_clear_raw(ConstByteView(six, 6), words) == StateError::None);
  CHECK(words[0] == 0x04030201u && words[1] == 0x00000605u && words[2] == 0x04030201u && words[3] == 0x00000605u);
  uint8_t sixteen[16];
  for (uint32_t i = 0; i < 16; ++i) sixteen[i] = static_cast<uint8_t>(i);
  CHECK(state::pack_clear_raw(ConstByteView(sixteen, 16), words) == StateError::None && words[3] == 0x0F0E0D0Cu);
  const uint8_t five[5] = {};
  CHECK(state::pack_clear_raw(ConstByteView(five, 5), words) == StateError::BadArguments);
  CHECK(state::pack_clear_raw(ConstByteView(), words) == StateError::BadArguments);
  // R8G8B8A8 internal: 32768 / 65535 x 255 = 127.502 -> 128.
  CHECK(state::pack_clear_unorm(PixelFormat::kR8G8B8A8_UNORM, {0xFFFF, 0, 0x8000, 0xFFFF}, false, words) == StateError::None);
  CHECK(words[0] == 0xFF8000FFu && words[1] == words[0] && words[3] == words[0]);
  // No alpha in memory: alpha reads one.
  CHECK(state::pack_clear_unorm(PixelFormat::kR8G8B8X8_UNORM, {0, 0, 0, 0}, false, words) == StateError::None && words[0] == 0xFF000000u);
  // R5G6B5A0: R 5.5, G 6.4, B 5.5, A 0.2 bits.
  CHECK(state::pack_clear_unorm(PixelFormat::kR5G6B5_UNORM, {0xFFFF, 0xFFFF, 0, 0}, false, words) == StateError::None);
  CHECK(words[0] == ((31u << 5) | ((63u << 4) << 10)));
  CHECK(state::pack_clear_unorm(PixelFormat::kR5G6B5_UNORM, {0x8000, 0, 0, 0}, false, words) == StateError::None && words[0] == (16u << 5));
  CHECK(state::pack_clear_unorm(PixelFormat::kR5G6B5_UNORM, {0x8000, 0, 0, 0}, true, words) == StateError::None && words[0] == 496u);
  // R10G10B10A2 and R4G4B4A4.
  CHECK(state::pack_clear_unorm(PixelFormat::kR10G10B10A2_UNORM, {0, 0xFFFF, 0, 0xFFFF}, false, words) == StateError::None);
  CHECK(words[0] == ((1023u << 10) | (3u << 30)));
  CHECK(state::pack_clear_unorm(PixelFormat::kR4G4B4A4_UNORM, {0xFFFF, 0, 0, 0xFFFF}, false, words) == StateError::None);
  CHECK(words[0] == ((15u << 4) | ((15u << 4) << 24)));
  CHECK(state::pack_clear_unorm(PixelFormat::kR16G16B16A16_FLOAT, {0, 0, 0, 0}, false, words) == StateError::Unsupported);
  CHECK(state::pack_clear_unorm(PixelFormat::kR32_UINT, {0, 0, 0, 0}, false, words) == StateError::Unsupported);
  CHECK(state::pack_clear_unorm(PixelFormat::kZ16_UNORM, {0, 0, 0, 0}, false, words) == StateError::BadArguments);
  // Swizzles: memory slot i takes the channel the component order puts there.
  auto sw = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a | (b << 3) | (c << 6) | (d << 9); };
  CHECK(*state::render_target_swizzle(PixelFormat::kR8G8B8A8_UNORM) == sw(0, 1, 2, 3));
  CHECK(*state::render_target_swizzle(PixelFormat::kB8G8R8A8_UNORM) == sw(2, 1, 0, 3));
  CHECK(*state::render_target_swizzle(PixelFormat::kA8R8G8B8_UNORM) == sw(3, 0, 1, 2));
  CHECK(*state::render_target_swizzle(PixelFormat::kX8R8G8B8_UNORM) == sw(5, 0, 1, 2));
  CHECK(*state::render_target_swizzle(PixelFormat::kL8A8_UNORM) == sw(0, 3, 4, 4));
  CHECK(*state::render_target_swizzle(PixelFormat::kA8_UNORM) == sw(3, 4, 4, 4));
  CHECK(!state::render_target_swizzle(PixelFormat::kZ16_UNORM));
}

// --- Framebuffer descriptor

void test_framebuffer_descriptor() {
  alignas(64) static uint8_t memory[1024];
  memset(memory, 0xEE, sizeof(memory));
  state::ColourTarget rts[2];
  rts[0].format = PixelFormat::kB8G8R8A8_UNORM;
  rts[0].base = 0x20'0000;
  rts[0].row_stride = 4 * 100;
  rts[0].clear = true;
  rts[0].clear_words[0] = 0x11223344;
  rts[0].clear_words[1] = 0x55667788;
  rts[1].format = PixelFormat::kR16G16B16A16_FLOAT;
  rts[1].modifier = layout::Modifier::UInterleaved;
  rts[1].base = 0x30'0000;
  rts[1].row_stride = 8 * 256 * 7;
  rts[1].dithering = false;
  state::DepthStencilTarget zs;
  zs.format = PixelFormat::kZ32_FLOAT;
  zs.modifier = layout::Modifier::Linear;
  zs.base = 0x40'0000;
  zs.row_stride = 400;
  zs.clear_depth = true;
  zs.depth_clear = 0x3F000000u;
  state::FramebufferDesc fb;
  fb.width = 100;
  fb.height = 50;
  fb.bound_min_x = 2;
  fb.bound_max_y = 40;
  fb.sample_positions = 0x50'0000;
  fb.tiler = 0x60'0040;
  fb.colour = ArrayView<const state::ColourTarget>(rts, 2);
  fb.zs = &zs;
  fb.frame_shaders.pre_frame0 = desc::PrePostFrameShaderMode::kIntersect;
  fb.frame_shaders.pre_frame1 = desc::PrePostFrameShaderMode::kEarlyZsAlways;
  fb.frame_shaders.draws = 0x70'0000;
  fb.frame_argument = 7;
  fb.internal_layer_index = 3;
  state::FramebufferResult result;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x1000, fb, g57(), &result) == StateError::None);
  CHECK(result.bytes == 128 + 64 + 128 && result.render_targets == 2);
  CHECK(result.pointer == (0x1000u | 1u | 2u | (1u << 2)));
  // Tile buffer: 4 + 8 bytes per pixel -> 8192 >> 4 = 512 -> 256 pixels; allocation 12 x 256 = 3072; depth 4 bytes -> 4096 >> 2 = 1024.
  CHECK(result.tile.pixels == 256 && result.tile.colour_buffer_allocation == 3072);
  const uint8_t* p = memory;
  CHECK(get(p, 64, desc::FramebufferParameters::kPreFrame0) == desc::PrePostFrameShaderMode::kAlways);   // intersect -> always (cleared)
  CHECK(get(p, 64, desc::FramebufferParameters::kPreFrame1) == desc::PrePostFrameShaderMode::kEarlyZsAlways);
  CHECK(get(p, 64, desc::FramebufferParameters::kPostFrame) == 0);
  CHECK(get(p, 64, desc::FramebufferParameters::kInternalLayerIndex) == 3 && get(p, 64, desc::FramebufferParameters::kFrameArgument) == 7);
  CHECK(get(p, 64, desc::FramebufferParameters::kSampleLocations) == 0x50'0000);
  CHECK(get(p, 64, desc::FramebufferParameters::kFrameShaderDCDs) == 0x70'0000);
  CHECK(getv(p, 64, desc::FramebufferParameters::kWidth) == 100 && getv(p, 64, desc::FramebufferParameters::kHeight) == 50);
  CHECK(get(p, 64, desc::FramebufferParameters::kBoundMinX) == 2 && get(p, 64, desc::FramebufferParameters::kBoundMinY) == 0);
  CHECK(get(p, 64, desc::FramebufferParameters::kBoundMaxX) == 99 && get(p, 64, desc::FramebufferParameters::kBoundMaxY) == 40);
  CHECK(get(p, 64, desc::FramebufferParameters::kSampleCount) == 0 && get(p, 64, desc::FramebufferParameters::kSamplePattern) == 0);
  CHECK(get(p, 64, desc::FramebufferParameters::kTieBreakRule) == desc::TieBreakRule::kMinus180In0Out);
  CHECK(get(p, 64, desc::FramebufferParameters::kEffectiveTileSize) == 8);
  CHECK(get(p, 64, desc::FramebufferParameters::kFirstProvokingVertex) == 1 &&
        get(p, 64, desc::FramebufferParameters::kPointSpriteCoordOriginMaxY) == 1);
  CHECK(getv(p, 64, desc::FramebufferParameters::kRenderTargetCount) == 2);
  CHECK(getv(p, 64, desc::FramebufferParameters::kColorBufferAllocation) == 3072);
  CHECK(get(p, 64, desc::FramebufferParameters::kZInternalFormat) == desc::ZInternalFormat::kD32);
  CHECK(get(p, 64, desc::FramebufferParameters::kZWriteEnable) == 1 && get(p, 64, desc::FramebufferParameters::kSWriteEnable) == 0);
  CHECK(get(p, 64, desc::FramebufferParameters::kHasZsCrcExtension) == 1);
  CHECK(get(p, 64, desc::FramebufferParameters::kZClear) == 0x3F000000u && get(p, 64, desc::FramebufferParameters::kTiler) == 0x60'0040);
  bool padding_zero = true;
  for (uint32_t i = 64; i < 128; ++i) padding_zero &= memory[i] == 0;
  CHECK(padding_zero);
  // ZS/CRC extension.
  const uint8_t* e = memory + 128;
  CHECK(get(e, 64, desc::ZsTarget::kWriteFormat) == desc::ZsFormat::kD32 && get(e, 64, desc::ZsTarget::kBlockFormat) == desc::BlockFormat::kLinear);
  CHECK(get(e, 64, desc::ZsTarget::kMsaa) == desc::Msaa::kSingle && get(e, 64, desc::ZsTarget::kCleanTileWriteEnable) == 1);
  CHECK(get(e, 64, desc::ZsTarget::kBase) == 0x40'0000 && get(e, 64, desc::ZsTarget::kRowStride) == 400);
  CHECK(get(e, 64, desc::STarget::kWriteFormat) == 0 && get(e, 64, desc::STarget::kBase) == 0);
  // Render target 0: BGRA8 linear, cleared.
  const uint8_t* r0 = memory + 192;
  CHECK(getv(r0, 64, desc::RgbRenderTarget::kInternalBufferOffset) == 0);
  CHECK(get(r0, 64, desc::RgbRenderTarget::kInternalFormat) == desc::ColorBufferInternalFormat::kR8g8b8a8);
  CHECK(get(r0, 64, desc::RgbRenderTarget::kWriteEnable) == 1 && get(r0, 64, desc::RgbRenderTarget::kWritebackFormat) == desc::ColorFormat::kR8g8b8a8);
  CHECK(get(r0, 64, desc::RgbRenderTarget::kWritebackBlockFormat) == desc::BlockFormat::kLinear);
  CHECK(get(r0, 64, desc::RgbRenderTarget::kWritebackMsaa) == desc::Msaa::kSingle && get(r0, 64, desc::RgbRenderTarget::kSRGB) == 0);
  CHECK(get(r0, 64, desc::RgbRenderTarget::kDitheringEnable) == 1 && get(r0, 64, desc::RgbRenderTarget::kSwizzle) == (2u | (1u << 3) | (3u << 9)));
  CHECK(get(r0, 64, desc::RgbRenderTarget::kCleanTileWriteEnable) == 1);
  CHECK(*pack::get_u64(ConstByteView(r0, 64), 32) == 0x20'0000 && *pack::get_u32(ConstByteView(r0, 64), 40) == 400);
  CHECK(*pack::get_u32(ConstByteView(r0, 64), 48) == 0x11223344u && *pack::get_u32(ConstByteView(r0, 64), 52) == 0x55667788u);
  // Render target 1: RGBA16F U-interleaved, after 4 x 256 bytes of the first.
  const uint8_t* r1 = memory + 256;
  CHECK(getv(r1, 64, desc::RgbRenderTarget::kInternalBufferOffset) == 1024);
  CHECK(get(r1, 64, desc::RgbRenderTarget::kInternalFormat) == desc::ColorBufferInternalFormat::kRgba16f);
  CHECK(get(r1, 64, desc::RgbRenderTarget::kWritebackFloatFormat) == desc::FloatColorFormat::kRgba16f);
  CHECK(get(r1, 64, desc::RgbRenderTarget::kWritebackBlockFormat) == desc::BlockFormat::kTiledUInterleaved);
  CHECK(get(r1, 64, desc::RgbRenderTarget::kCleanTileWriteEnable) == 0 && get(r1, 64, desc::RgbRenderTarget::kDitheringEnable) == 0);
  CHECK(*pack::get_u32(ConstByteView(r1, 64), 48) == 0);   // no clear words without a clear
  CHECK(memory[320] == 0xEE);                              // nothing past the descriptor

  // No colour target: one disabled RGBA8 target; no extension.
  state::FramebufferDesc empty;
  empty.width = 16;
  empty.height = 16;
  empty.sample_positions = 0x50'0000;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, empty, g57(), &result) == StateError::None);
  CHECK(result.bytes == 192 && result.render_targets == 1 && result.pointer == (0x2000u | 1u));
  CHECK(get(memory + 128, 64, desc::RgbRenderTarget::kWriteEnable) == 0);
  CHECK(get(memory + 128, 64, desc::RgbRenderTarget::kInternalFormat) == desc::ColorBufferInternalFormat::kR8g8b8a8);
  CHECK(getv(memory, 64, desc::FramebufferParameters::kRenderTargetCount) == 1 && get(memory, 64, desc::FramebufferParameters::kHasZsCrcExtension) == 0);
  CHECK(get(memory, 64, desc::FramebufferParameters::kZInternalFormat) == desc::ZInternalFormat::kD24);   // the default without depth

  // 4x MSAA with a resolved single-sampled target and a multisampled one; D24S8 cleared stencil; 16x tie-break.
  state::ColourTarget msaa[2];
  msaa[0].base = 0x20'0000;
  msaa[0].row_stride = 64;
  msaa[0].samples = 1;
  msaa[1].base = 0x21'0000;
  msaa[1].row_stride = 64;
  msaa[1].surface_stride = 0x1000;
  msaa[1].samples = 4;
  state::DepthStencilTarget ds;
  ds.base = 0x40'0000;
  ds.row_stride = 64 * 4;
  ds.samples = 4;
  ds.clear_stencil = true;
  ds.stencil_clear = 0x5A;
  state::FramebufferDesc multi;
  multi.width = 64;
  multi.height = 64;
  multi.samples = 4;
  multi.sample_positions = 0x50'0000;
  multi.colour = ArrayView<const state::ColourTarget>(msaa, 2);
  multi.zs = &ds;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, multi, g57(), &result) == StateError::None);
  CHECK(get(memory, 64, desc::FramebufferParameters::kSampleCount) == 2 &&
        get(memory, 64, desc::FramebufferParameters::kSamplePattern) == desc::SamplePattern::kRotated4xGrid);
  CHECK(get(memory, 64, desc::FramebufferParameters::kSampleLocations) == 0x50'0000 + 512);
  CHECK(get(memory, 64, desc::FramebufferParameters::kSClear) == 0x5A && get(memory, 64, desc::FramebufferParameters::kSWriteEnable) == 1);
  CHECK(get(memory + 128, 64, desc::ZsTarget::kWriteFormat) == desc::ZsFormat::kD24s8 && get(memory + 128, 64, desc::ZsTarget::kMsaa) == desc::Msaa::kLayered);
  CHECK(get(memory + 128, 64, desc::ZsTarget::kCleanTileWriteEnable) == 1);
  CHECK(get(memory + 192, 64, desc::RgbRenderTarget::kWritebackMsaa) == desc::Msaa::kAverage);
  CHECK(get(memory + 256, 64, desc::RgbRenderTarget::kWritebackMsaa) == desc::Msaa::kLayered);
  CHECK(getv(memory + 256, 64, desc::RgbRenderTarget::kInternalBufferOffset) == 4u * 4 * result.tile.pixels);   // 4 bytes x 4 samples x tile
  multi.samples = 16;
  msaa[1].samples = 16;
  ds.samples = 16;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, multi, g57(), &result) == StateError::None);
  CHECK(get(memory, 64, desc::FramebufferParameters::kTieBreakRule) == desc::TieBreakRule::kMinus180Out0In);

  // Z32F + S8 in its own plane, and an AFBC colour target.
  state::ColourTarget afbc;
  afbc.modifier = layout::Modifier::Afbc;
  afbc.base = 0x80'0000;
  afbc.row_stride = 16 * 4;
  afbc.afbc_body_offset = 4096;
  afbc.afbc.superblock = desc::AfbcSuperblockSize::kN32x8;
  afbc.afbc_split_block = true;
  state::DepthStencilTarget separate;
  separate.format = PixelFormat::kZ32_FLOAT_S8X24_UINT;
  separate.base = 0x40'0000;
  separate.row_stride = 4 * 256;
  separate.stencil_base = 0x48'0000;
  separate.stencil_row_stride = 256;
  separate.stencil_modifier = layout::Modifier::Linear;
  separate.clear_stencil = true;
  state::FramebufferDesc mixed;
  mixed.width = 64;
  mixed.height = 32;
  mixed.sample_positions = 0x50'0000;
  mixed.colour = ArrayView<const state::ColourTarget>(&afbc, 1);
  mixed.zs = &separate;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, mixed, g57(), &result) == StateError::None);
  CHECK(get(memory + 128, 64, desc::ZsTarget::kWriteFormat) == desc::ZsFormat::kD32);
  CHECK(get(memory + 128, 64, desc::STarget::kWriteFormat) == desc::SFormat::kS8 &&
        get(memory + 128, 64, desc::STarget::kBlockFormat) == desc::BlockFormat::kLinear);
  CHECK(get(memory + 128, 64, desc::STarget::kBase) == 0x48'0000 && get(memory + 128, 64, desc::STarget::kRowStride) == 256);
  const uint8_t* a = memory + 192;
  CHECK(get(a, 64, desc::AfbcRgbRenderTarget::kWritebackBlockFormat) == desc::BlockFormat::kAfbc);
  CHECK(get(a, 64, desc::AfbcRgbRenderTarget::kWideBlock) == 1 && get(a, 64, desc::AfbcRgbRenderTarget::kSplitBlock) == 1);
  CHECK(get(a, 64, desc::AfbcRgbRenderTarget::kCompressionMode) == desc::AfbcCompressionMode::kR8g8b8a8);
  CHECK(get(a, 64, desc::AfbcRgbRenderTarget::kHeader) == 0x80'0000 && get(a, 64, desc::AfbcRgbRenderTarget::kRowStride) == 64);
  CHECK(get(a, 64, desc::AfbcRgbRenderTarget::kBodyOffset) == 4096);
  afbc.afbc.tiled_headers = true;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, mixed, g57(), &result) == StateError::None);
  CHECK(get(a, 64, desc::AfbcRgbRenderTarget::kWritebackBlockFormat) == desc::BlockFormat::kAfbcTiled);
}

void test_framebuffer_refusals() {
  alignas(64) static uint8_t memory[1024];
  state::ColourTarget rt;
  rt.base = 0x20'0000;
  rt.row_stride = 256;
  state::FramebufferDesc fb;
  fb.width = 64;
  fb.height = 64;
  fb.sample_positions = 0x50'0000;
  fb.colour = ArrayView<const state::ColourTarget>(&rt, 1);
  state::FramebufferResult result;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, fb, g57(), &result) == StateError::None);
  memset(memory, 0xEE, sizeof(memory));
  auto refused = [&](const state::FramebufferDesc& d, uint64_t address, StateError expected) {
    const StateError error = state::write_framebuffer(ByteView(memory, sizeof(memory)), address, d, g57(), &result);
    bool untouched = true;
    for (uint8_t b : memory) untouched &= b == 0xEE;
    return error == expected && untouched;
  };
  CHECK(refused(fb, 0x2010, StateError::Misaligned));
  CHECK(refused(fb, 0, StateError::Misaligned));
  state::FramebufferDesc d = fb;
  d.width = 0;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  d = fb;
  d.height = 65537;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  d = fb;
  d.bound_min_x = 64;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  d = fb;
  d.samples = 2;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  d = fb;
  d.sample_positions = 0;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  d = fb;
  d.tiler = 0x60'0010;
  CHECK(refused(d, 0x2000, StateError::Misaligned));
  d = fb;
  d.frame_shaders.post_frame = desc::PrePostFrameShaderMode::kAlways;
  CHECK(refused(d, 0x2000, StateError::Misaligned));   // no Draw records
  d.frame_shaders.post_frame = 4;
  d.frame_shaders.draws = 0x70'0000;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  state::ColourTarget nine[9];
  for (state::ColourTarget& t : nine) t = rt;
  d = fb;
  d.colour = ArrayView<const state::ColourTarget>(nine, 9);
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  // Eight RGBA32 targets at 16x do not fit the tile buffer.
  for (state::ColourTarget& t : nine) {
    t.format = PixelFormat::kR32G32B32A32_UINT;
    t.samples = 16;
    t.surface_stride = 0x10000;
  }
  d = fb;
  d.samples = 16;
  d.colour = ArrayView<const state::ColourTarget>(nine, 8);
  CHECK(refused(d, 0x2000, StateError::Overflow));
  state::ColourTarget bad = rt;
  bad.format = PixelFormat::kZ16_UNORM;   // not renderable as colour
  d = fb;
  d.colour = ArrayView<const state::ColourTarget>(&bad, 1);
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  bad = rt;
  bad.base = 0x20'0020;
  d.colour = ArrayView<const state::ColourTarget>(&bad, 1);
  CHECK(refused(d, 0x2000, StateError::Misaligned));
  bad = rt;
  bad.modifier = layout::Modifier::UInterleaved;
  bad.row_stride = 100;                   // a tile row not 64-byte aligned
  d.colour = ArrayView<const state::ColourTarget>(&bad, 1);
  CHECK(refused(d, 0x2000, StateError::Misaligned));
  bad = rt;
  bad.samples = 4;                        // differs from the framebuffer's 1
  d.colour = ArrayView<const state::ColourTarget>(&bad, 1);
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  bad = rt;
  bad.format = PixelFormat::kR32_UINT;    // RAW: no AFBC
  bad.modifier = layout::Modifier::Afbc;
  bad.afbc_body_offset = 4096;
  d.colour = ArrayView<const state::ColourTarget>(&bad, 1);
  CHECK(refused(d, 0x2000, StateError::Unsupported));
  bad.format = PixelFormat::kR8G8B8A8_UNORM;
  bad.afbc_body_offset = 0;
  CHECK(refused(d, 0x2000, StateError::Misaligned));
  // Depth: a resolve is refused, a separate stencil plane is required, a colour format is not depth.
  state::DepthStencilTarget zs;
  zs.base = 0x40'0000;
  zs.row_stride = 256;
  d = fb;
  d.zs = &zs;
  d.samples = 4;
  rt.samples = 4;
  rt.surface_stride = 0x4000;
  CHECK(refused(d, 0x2000, StateError::BadArguments));   // single-sampled depth under 4x
  rt.samples = 1;
  rt.surface_stride = 0;
  d.samples = 1;
  zs.format = PixelFormat::kZ32_FLOAT_S8X24_UINT;
  CHECK(refused(d, 0x2000, StateError::Misaligned));     // no stencil plane
  zs.format = PixelFormat::kR8G8B8A8_UNORM;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  // A CRC buffer for a target that does not exist.
  state::CrcBuffer crc;
  crc.base = 0x90'0000;
  crc.row_stride = 64;
  crc.render_target = 1;
  d = fb;
  d.crc = &crc;
  CHECK(refused(d, 0x2000, StateError::BadArguments));
  crc.render_target = 0;
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, d, g57(), &result) == StateError::None);
  CHECK(result.bytes == 256 && (result.pointer & 2) != 0);
  CHECK(get(memory, 64, desc::FramebufferParameters::kCrcReadEnable) == 1 && get(memory, 64, desc::FramebufferParameters::kCrcWriteEnable) == 1);
  CHECK(get(memory + 128, 64, desc::Crc::kBase) == 0x90'0000 && get(memory + 128, 64, desc::Crc::kRowStride) == 64);
  // Too little room.
  memset(memory, 0xEE, sizeof(memory));
  CHECK(state::write_framebuffer(ByteView(memory, 191), 0x2000, fb, g57(), &result) == StateError::NoSpace && memory[0] == 0xEE);
  CHECK(state::write_framebuffer(ByteView(memory, sizeof(memory)), 0x2000, fb, g57(), nullptr) == StateError::BadArguments);
  // The pointer helper.
  CHECK(*state::framebuffer_pointer(0x4000, false, 8) == (0x4000u | 1u | (7u << 2)));
  CHECK(!state::framebuffer_pointer(0x4020, false, 1) && !state::framebuffer_pointer(0x4000, false, 9) && !state::framebuffer_pointer(0x4000, true, 0));
}

void test_fragment_job_encoding() {
  alignas(128) static uint8_t memory[1024];
  memset(memory, 0, sizeof(memory));
  MaliValhallJmChainBuilder chain(ByteView(memory, sizeof(memory)), 0x10000);
  state::FragmentJobDesc job;
  job.framebuffer_pointer = 0x4000 | 1 | 2 | (1u << 2);
  job.min_x = 17;
  job.min_y = 0;
  job.max_x = 99;
  job.max_y = 49;
  job.tile_render_order = desc::TileRenderOrder::kHorizontal;
  uint64_t address = 0;
  CHECK(state::add_fragment_job(chain, job, JobOptions(), &address) == ChainError::None && address == 0x10000);
  const uint8_t* payload = memory + 32;
  CHECK(get(payload, 32, desc::FragmentJobPayload::kBoundMinX) == 1 && get(payload, 32, desc::FragmentJobPayload::kBoundMinY) == 0);
  CHECK(get(payload, 32, desc::FragmentJobPayload::kBoundMaxX) == 6 && get(payload, 32, desc::FragmentJobPayload::kBoundMaxY) == 3);
  CHECK(get(payload, 32, desc::FragmentJobPayload::kTileRenderOrder) == desc::TileRenderOrder::kHorizontal);
  CHECK(get(payload, 32, desc::FragmentJobPayload::kHasTileEnableMap) == 0 && get(payload, 32, desc::FragmentJobPayload::kFramebuffer) == job.framebuffer_pointer);
  CHECK(get(memory, 32, desc::JobHeader::kType) == desc::JobType::kFragment);
  CHECK(check_chain(ConstByteView(memory, sizeof(memory)), 0x10000, 0x10000, nullptr) == ChainCheck::Ok);
  // A tile-enable map.
  job.tile_enable_map = 0x9000;
  job.tile_enable_map_row_stride = 8;
  CHECK(state::add_fragment_job(chain, job) == ChainError::None);
  const uint8_t* second = memory + 128 + 32;
  CHECK(get(second, 32, desc::FragmentJobPayload::kHasTileEnableMap) == 1 && get(second, 32, desc::FragmentJobPayload::kTileEnableMap) == 0x9000);
  CHECK(get(second, 32, desc::FragmentJobPayload::kTileEnableMapRowStride) == 8);
  // Refusals add nothing.
  const uint32_t jobs = chain.job_count();
  state::FragmentJobDesc bad = job;
  bad.framebuffer_pointer = 0x4000;   // no type tag
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  bad = job;
  bad.framebuffer_pointer = 1;        // no address
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  bad = job;
  bad.framebuffer_pointer = 0x4000 | 1 | (8u << 2);   // nine targets
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  bad = job;
  bad.min_x = 100;
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  bad = job;
  bad.max_y = 65536;
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  bad = job;
  bad.tile_enable_map_row_stride = 0;
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  bad = job;
  bad.tile_render_order = 7;
  CHECK(state::add_fragment_job(chain, bad) == ChainError::BadArguments);
  CHECK(chain.job_count() == jobs);
}

// --- Blend (11.7)

state::BlendState blending(state::BlendOp op, state::BlendFactor src, state::BlendFactor dst) {
  state::BlendState s;
  s.enable = true;
  s.rgb = {op, src, dst};
  s.alpha = s.rgb;
  return s;
}
constexpr uint32_t both(uint32_t function, uint32_t mask = 0xF) { return function | (function << 12) | (mask << 28); }

void test_blend_equations() {
  using state::BlendFactor;
  using state::BlendOp;
  state::BlendState replace;
  CHECK(*state::blend_equation(replace, false) == both(0x921));   // A zero, B src, C zero inverted (one)
  CHECK(state::blend_is_opaque(replace) && !state::blend_reads_destination(replace));
  // src a + dst (1 - a) = dst + (src - dst) a.
  state::BlendState alpha = blending(BlendOp::Add, BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha);
  CHECK(*state::blend_equation(alpha, false) == both(0x503));
  CHECK(!state::blend_is_opaque(alpha) && state::blend_reads_destination(alpha));
  // src (1 - a) + dst a = dst + (src - dst)(1 - a).
  CHECK(*state::blend_equation(blending(BlendOp::Add, BlendFactor::OneMinusSrcAlpha, BlendFactor::SrcAlpha), false) == both(0xD03));
  // Subtract with a factor and its inverse: src a - dst (1 - a) = -dst + (src + dst) a.
  CHECK(*state::blend_equation(blending(BlendOp::Subtract, BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha), false) == both(0x51B));
  // Reverse subtract: dst (1 - a) - src a = dst - (src + dst) a.
  CHECK(*state::blend_equation(blending(BlendOp::ReverseSubtract, BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha), false) == both(0x593));
  // Additive, subtractive.
  CHECK(*state::blend_equation(blending(BlendOp::Add, BlendFactor::One, BlendFactor::One), false) == both(0x932));
  CHECK(*state::blend_equation(blending(BlendOp::Subtract, BlendFactor::One, BlendFactor::One), false) == both(0x9B2));
  CHECK(*state::blend_equation(blending(BlendOp::ReverseSubtract, BlendFactor::One, BlendFactor::One), false) == both(0x93A));
  // dst - src a: A dst, B src negated, C src alpha.
  CHECK(*state::blend_equation(blending(BlendOp::ReverseSubtract, BlendFactor::SrcAlpha, BlendFactor::One), false) == both(0x5A3));
  // Modulate (src x dst), and src x 0 - dst x Fd.
  CHECK(*state::blend_equation(blending(BlendOp::Add, BlendFactor::DstColor, BlendFactor::Zero), false) == (0x321 | (0x621u << 12) | (0xFu << 28)));
  CHECK(*state::blend_equation(blending(BlendOp::Subtract, BlendFactor::Zero, BlendFactor::SrcColor), false) == (0x2B1 | (0x5B1u << 12) | (0xFu << 28)));
  // 2 x src x dst.
  CHECK(*state::blend_equation(blending(BlendOp::Add, BlendFactor::DstColor, BlendFactor::SrcColor), false) == both(0x431));
  // Equal factors: (src + dst) x constant, with one constant value.
  state::BlendState constant = blending(BlendOp::Add, BlendFactor::ConstantColor, BlendFactor::ConstantColor);
  for (uint16_t& c : constant.constant) c = 0x8000;
  CHECK(*state::blend_equation(constant, false) == both(0x711));
  constant.constant[1] = 0x4000;   // the colour channels disagree
  CHECK(!state::blend_equation(constant, false));
  constant.constant[1] = 0x8000;
  constant.constant[3] = 0x1000;   // alpha reads constant[3] (a colour factor in alpha means alpha)
  CHECK(!state::blend_equation(constant, false));
  constant.alpha = {BlendOp::Add, BlendFactor::One, BlendFactor::Zero};   // alpha no longer reads the constant
  CHECK(state::blend_equation(constant, false).has_value());
  // Write mask, and a partial mask reads the destination.
  replace.write_mask = 0x7;
  CHECK(*state::blend_equation(replace, false) == both(0x921, 0x7) && state::blend_reads_destination(replace) && !state::blend_is_opaque(replace));
  // Needs a blend shader.
  CHECK(!state::blend_equation(blending(BlendOp::Min, BlendFactor::One, BlendFactor::One), false));
  CHECK(!state::blend_equation(blending(BlendOp::Max, BlendFactor::One, BlendFactor::One), false));
  CHECK(!state::blend_equation(blending(BlendOp::Add, BlendFactor::SrcColor, BlendFactor::DstColor), false));
  CHECK(!state::blend_equation(blending(BlendOp::Add, BlendFactor::Src1Color, BlendFactor::Zero), false));
  state::BlendState saturate = blending(BlendOp::Add, BlendFactor::SrcAlphaSaturate, BlendFactor::One);
  CHECK(!state::blend_equation(saturate, false));    // in the colour channels
  saturate.rgb = {BlendOp::Add, BlendFactor::One, BlendFactor::Zero};
  CHECK(*state::blend_equation(saturate, false) == (0x921 | (0x932u << 12) | (0xFu << 28)));   // alpha: saturate is one
  // Float targets: only zero, one, src alpha and its inverse, plus two special cases.
  CHECK(state::blend_equation(alpha, true).has_value());
  CHECK(!state::blend_equation(blending(BlendOp::Add, BlendFactor::DstColor, BlendFactor::Zero), true));
  CHECK(state::blend_equation(blending(BlendOp::Add, BlendFactor::Zero, BlendFactor::OneMinusSrcColor), true).has_value());
  CHECK(!state::blend_equation(constant, true));
  // Blend constants: scaled to the channel bits, left-aligned.
  CHECK(*state::blend_constant_field(PixelFormat::kR8G8B8A8_UNORM, 0x8000) == 0x7F80);
  CHECK(*state::blend_constant_field(PixelFormat::kR8G8B8A8_UNORM, 0xFFFF) == 0xFF00);
  CHECK(*state::blend_constant_field(PixelFormat::kR5G6B5_UNORM, 0xFFFF) == 0xF800);
  CHECK(*state::blend_constant_field(PixelFormat::kR10G10B10A2_UNORM, 0xFFFF) == 0xFFC0);
  CHECK(*state::blend_constant_field(PixelFormat::kR4G4B4A4_UNORM, 0) == 0);
  CHECK(!state::blend_constant_field(PixelFormat::kR16G16B16A16_FLOAT, 0x8000) && !state::blend_constant_field(PixelFormat::kR32_UINT, 1));
}

void test_blend_descriptors() {
  using state::BlendFactor;
  using state::BlendOp;
  uint8_t out[16];
  // Fixed function, alpha blending, BGRA8.
  state::BlendTarget target;
  target.format = PixelFormat::kB8G8R8A8_SRGB;
  target.render_target = 2;
  target.state = blending(BlendOp::Add, BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha);
  memset(out, 0xEE, sizeof(out));
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::None);
  CHECK(get(out, 16, desc::Blend::kLoadDestination) == 1 && get(out, 16, desc::Blend::kEnable) == 1 && get(out, 16, desc::Blend::kSRGB) == 1);
  CHECK(get(out, 16, desc::Blend::kRoundToFbPrecision) == 0 && get(out, 16, desc::Blend::kAlphaToOne) == 0);
  CHECK(get(out, 16, desc::Blend::kBlendConstant) == 0 && get(out, 16, desc::Blend::kEquation) == both(0x503));
  CHECK(get(out + 8, 8, desc::InternalBlend::kMode) == desc::BlendMode::kFixedFunction);
  CHECK(get(out + 8, 8, desc::BlendFixedFunction::kNumComps) == 3 && get(out + 8, 8, desc::BlendFixedFunction::kRt) == 2);
  CHECK(*pack::get_u32(ConstByteView(out, 16), 12) == *formats::blend_conversion_word(target.format));
  // Opaque: a plain store of every channel; dithering off rounds to the framebuffer's precision.
  target.state = state::BlendState{};
  target.dithered = false;
  target.alpha_to_one = true;
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::None);
  CHECK(get(out + 8, 8, desc::InternalBlend::kMode) == desc::BlendMode::kOpaque && get(out, 16, desc::Blend::kLoadDestination) == 0);
  CHECK(get(out, 16, desc::Blend::kRoundToFbPrecision) == 1 && get(out, 16, desc::Blend::kAlphaToOne) == 1);
  // RGB1: the conversion is told RGBA.
  target.format = PixelFormat::kR8G8B8X8_UNORM;
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::None);
  CHECK((*pack::get_u32(ConstByteView(out, 16), 12) & 0xFFFu) == 0 && (*formats::pixel_format_word(target.format) & 0xFFFu) == 16);
  // The blend constant in the target's precision.
  target.format = PixelFormat::kR5G6B5_UNORM;
  target.state = blending(BlendOp::Add, BlendFactor::ConstantAlpha, BlendFactor::OneMinusConstantAlpha);
  target.state.constant[3] = 0xFFFF;
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::None && get(out, 16, desc::Blend::kBlendConstant) == 0xF800);
  // A constant that differs between the channels read, MIN, a RAW target: a blend shader is needed.
  target.state = blending(BlendOp::Add, BlendFactor::ConstantColor, BlendFactor::Zero);
  target.state.constant[0] = 1;
  memset(out, 0xEE, sizeof(out));
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::Unsupported && out[0] == 0xEE);
  target.state = blending(BlendOp::Min, BlendFactor::One, BlendFactor::One);
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::Unsupported);
  target.format = PixelFormat::kR32_UINT;
  target.state = state::BlendState{};
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::Unsupported && out[0] == 0xEE);
  // A blend shader: the low 32 bits >> 4, in the fragment shader's 4 GiB region.
  target.shader = 0x1'2345'6780ull;
  target.fragment_shader = 0x1'0000'1000ull;
  target.state = blending(BlendOp::Min, BlendFactor::One, BlendFactor::One);
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::None);
  CHECK(get(out + 8, 8, desc::InternalBlend::kMode) == desc::BlendMode::kShader);
  CHECK(*pack::get_u32(ConstByteView(out, 16), 12) == 0x2345'6780u && get(out, 16, desc::Blend::kLoadDestination) == 1);
  target.shader = 0x1'2345'6788ull;
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::Misaligned);
  target.shader = 0x2'2345'6780ull;
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::Misaligned);
  target.fragment_shader = 0;
  CHECK(state::write_blend(ByteView(out, 16), target) == StateError::Misaligned);
  // A target without colour.
  state::BlendTarget off;
  off.enabled = false;
  memset(out, 0xEE, sizeof(out));
  CHECK(state::write_blend(ByteView(out, 16), off) == StateError::None);
  CHECK(get(out, 16, desc::Blend::kEnable) == 0 && get(out + 8, 8, desc::InternalBlend::kMode) == desc::BlendMode::kOff);
  CHECK(*pack::get_u32(ConstByteView(out, 16), 4) == 0);
  // Arguments.
  state::BlendTarget bad;
  bad.render_target = 8;
  CHECK(state::write_blend(ByteView(out, 16), bad) == StateError::BadArguments);
  bad.render_target = 0;
  bad.format = PixelFormat::kZ16_UNORM;
  CHECK(state::write_blend(ByteView(out, 16), bad) == StateError::BadArguments);
  CHECK(state::write_blend(ByteView(out, 15), off) == StateError::NoSpace);
}

// --- Fragment-only clears on the device model (section 18 step 9)

struct Rig {
  FakeMaliValhallJmBoard board;
  MaliValhallJmDevice device{board.arena};
  Rig() {
    board.power_on_by_hand();
    DeviceSetup setup;
    setup.registers = &board.gpu.registers();
    setup.time = &board.time;
    setup.window_bytes = board.gpu.registers().length();
    setup.start_housekeeping = false;
    if (device.start(setup) != StartError::None) abort();
  }
};

struct Pass {
  MaliValhallJmVm vm;
  DmaBuffer memory, colour, raw, depth;
  uint64_t memory_va = 0, colour_va = 0, raw_va = 0, depth_va = 0;
  explicit Pass(Rig& rig) : vm(rig.board.arena, rig.device.mmu()) {
    if (!vm.initialize()) abort();
    if (!memory.allocate(rig.board.arena, 16 * 1024) || !colour.allocate(rig.board.arena, 64 * 1024) || !raw.allocate(rig.board.arena, 64 * 1024) ||
        !depth.allocate(rig.board.arena, 64 * 1024)) {
      abort();
    }
    if (vm.map(memory.bus(), memory.size(), kMapRead | kMapWrite, &memory_va) != MapError::None) abort();
    if (vm.map(colour.bus(), colour.size(), kMapRead | kMapWrite, &colour_va) != MapError::None) abort();
    if (vm.map(raw.bus(), raw.size(), kMapRead | kMapWrite, &raw_va) != MapError::None) abort();
    if (vm.map(depth.bus(), depth.size(), kMapRead | kMapWrite, &depth_va) != MapError::None) abort();
  }
  uint8_t byte(DmaBuffer& buffer, uint64_t offset) {
    buffer.invalidate();
    return buffer.view()[offset];
  }
};

constexpr uint32_t kWidth = 40, kHeight = 24;

// Layout in `memory`: jobs at 0, the framebuffer at 4 KiB, the sample positions at 8 KiB.
bool submit_clear(Rig& rig, Pass& pass, const state::FramebufferDesc& fb_template, const state::FragmentJobDesc& job_template, FenceStatus* status,
                  state::FramebufferResult* result) {
  ByteView m = pass.memory.view();
  m.fill(0);
  bool ok = state::write_sample_positions(m.subview(8192, state::kSamplePositionBufferBytes)) == StateError::None;
  state::FramebufferDesc fb = fb_template;
  fb.sample_positions = pass.memory_va + 8192;
  ok &= state::write_framebuffer(m.subview(4096, 1024), pass.memory_va + 4096, fb, *rig.device.identity().model, result) == StateError::None;
  MaliValhallJmChainBuilder chain(m.first(4096), pass.memory_va);
  state::FragmentJobDesc job = job_template;
  job.framebuffer_pointer = result->pointer;
  ok &= state::add_fragment_job(chain, job) == ChainError::None;
  pass.memory.clean();
  ChainSubmission submission;
  submission.slot = 0;
  submission.first_job = chain.first();
  submission.vm = &pass.vm;
  submission.memory = ConstByteView(pass.memory.view());
  submission.memory_gpu_address = pass.memory_va;
  uint64_t fence = 0;
  ok &= rig.device.submit(submission, &fence) == SubmitError::None;
  *status = rig.device.wait(0, fence, 1'000'000);
  return ok;
}

void test_clear_on_model() {
  Rig rig;
  Pass pass(rig);
  pass.colour.view().fill(0x11);
  pass.colour.clean();
  pass.raw.view().fill(0x11);
  pass.raw.clean();
  pass.depth.view().fill(0x11);
  pass.depth.clean();
  // BGRA8 linear cleared to (R, G, B, A) = (0x10, 0x20, 0x30, 0x40); R32_UINT U-interleaved cleared to 0xDEADBEEF; Z32F linear cleared to 0.5.
  state::ColourTarget rts[2];
  rts[0].format = PixelFormat::kB8G8R8A8_UNORM;
  rts[0].base = pass.colour_va;
  rts[0].row_stride = 4 * kWidth;
  rts[0].clear = true;
  CHECK(state::pack_clear_unorm(rts[0].format, {0x1010, 0x2020, 0x3030, 0x4040}, false, rts[0].clear_words) == StateError::None);
  rts[1].format = PixelFormat::kR32_UINT;
  rts[1].modifier = layout::Modifier::UInterleaved;
  rts[1].base = pass.raw_va;
  rts[1].row_stride = 4 * 256 * 3;   // three tiles per row
  rts[1].clear = true;
  const uint8_t raw_pixel[4] = {0xEF, 0xBE, 0xAD, 0xDE};
  CHECK(state::pack_clear_raw(ConstByteView(raw_pixel, 4), rts[1].clear_words) == StateError::None);
  state::DepthStencilTarget zs;
  zs.format = PixelFormat::kZ32_FLOAT;
  zs.modifier = layout::Modifier::Linear;
  zs.base = pass.depth_va;
  zs.row_stride = 4 * kWidth;
  zs.clear_depth = true;
  zs.depth_clear = 0x3F000000u;
  state::FramebufferDesc fb;
  fb.width = kWidth;
  fb.height = kHeight;
  fb.colour = ArrayView<const state::ColourTarget>(rts, 2);
  fb.zs = &zs;
  state::FragmentJobDesc job;
  job.max_x = kWidth - 1;
  job.max_y = kHeight - 1;
  FenceStatus status = FenceStatus::Failed;
  state::FramebufferResult result;
  CHECK(submit_clear(rig, pass, fb, job, &status, &result) && status == FenceStatus::Done);
  CHECK(rig.board.gpu.fragment_jobs() == 1);
  const FakeMaliValhallJmGpu::FragmentSeen seen = rig.board.gpu.last_fragment();
  CHECK(seen.width == kWidth && seen.height == kHeight && seen.render_targets == 2 && seen.extension);
  CHECK(seen.bound_tiles[0] == 0 && seen.bound_tiles[2] == 2 && seen.bound_tiles[3] == 1);
  CHECK(seen.tile_size == result.tile.pixels && seen.colour_allocation == result.tile.colour_buffer_allocation);
  CHECK(seen.sample_locations == pass.memory_va + 8192 && seen.unmodelled_targets == 0);
  CHECK(seen.pixels_written == 3ull * kWidth * kHeight);
  bool colour_ok = true, raw_ok = true, depth_ok = true;
  for (uint32_t y = 0; y < kHeight; ++y) {
    for (uint32_t x = 0; x < kWidth; ++x) {
      const uint64_t linear = 4ull * (x + kWidth * y);
      colour_ok &= pass.byte(pass.colour, linear) == 0x30 && pass.byte(pass.colour, linear + 1) == 0x20 && pass.byte(pass.colour, linear + 2) == 0x10 &&
                   pass.byte(pass.colour, linear + 3) == 0x40;
      const uint64_t tiled = 4ull * 256 * 3 * (y / 16) + 4ull * 256 * (x / 16) + 4ull * layout::u_interleaved_index(x % 16, y % 16);
      raw_ok &= pass.byte(pass.raw, tiled) == 0xEF && pass.byte(pass.raw, tiled + 3) == 0xDE;
      depth_ok &= pass.byte(pass.depth, linear + 3) == 0x3F && pass.byte(pass.depth, linear) == 0;
    }
  }
  CHECK(colour_ok && raw_ok && depth_ok);
  CHECK(pass.byte(pass.colour, 4ull * kWidth * kHeight) == 0x11);   // nothing past the image
  CHECK(rig.board.gpu.violations().empty());

  // A bounding box: only pixels 8..19 x 4..9 change; the job covers the tiles holding them.
  pass.colour.view().fill(0x11);
  pass.colour.clean();
  rts[1].clear = false;   // not written back: a clean tile without a clear keeps memory as it is
  pass.raw.view().fill(0x22);
  pass.raw.clean();
  zs.clear_depth = false;
  pass.depth.view().fill(0x33);
  pass.depth.clean();
  fb.bound_min_x = 8;
  fb.bound_min_y = 4;
  fb.bound_max_x = 19;
  fb.bound_max_y = 9;
  job.min_x = 8;
  job.min_y = 4;
  job.max_x = 19;
  job.max_y = 9;
  CHECK(submit_clear(rig, pass, fb, job, &status, &result) && status == FenceStatus::Done);
  uint32_t changed = 0, wrong = 0;
  for (uint32_t y = 0; y < kHeight; ++y) {
    for (uint32_t x = 0; x < kWidth; ++x) {
      const bool inside = x >= 8 && x <= 19 && y >= 4 && y <= 9;
      const uint8_t b = pass.byte(pass.colour, 4ull * (x + kWidth * y));
      changed += b != 0x11;
      wrong += inside ? b != 0x30 : b != 0x11;
    }
  }
  CHECK(changed == 12 * 6 && wrong == 0);
  CHECK(pass.byte(pass.raw, 0) == 0x22 && pass.byte(pass.depth, 4ull * (8 + kWidth * 4)) == 0x33);
  CHECK(rig.board.gpu.last_fragment().pixels_written == 12 * 6);
  CHECK(rig.board.gpu.violations().empty());

  // A pointer that loses its type tag (the descriptor is still checked by the model): the job fails with DATA_INVALID_FAULT.
  ByteView m = pass.memory.view();
  MaliValhallJmChainBuilder chain(m.first(4096), pass.memory_va);
  CHECK(chain.add(desc::JobType::kFragment, desc::FragmentJobPayload::kBytes, JobOptions(), nullptr, nullptr) == ChainError::None);
  pass.memory.clean();
  ChainSubmission submission;
  submission.slot = 0;
  submission.first_job = chain.first();
  submission.vm = &pass.vm;
  submission.memory = ConstByteView(pass.memory.view());
  submission.memory_gpu_address = pass.memory_va;
  uint64_t fence = 0;
  CHECK(rig.device.submit(submission, &fence) == SubmitError::None);
  CHECK(rig.device.wait(0, fence, 1'000'000) == FenceStatus::Failed);
  CHECK(rig.device.jobs().last_failure().status == 0x58);
  CHECK(rig.board.gpu.violations().size() == 1);
}

}  // namespace

int main() {
  test_tiler_heap();
  test_hierarchy_mask();
  test_tiler_context();
  test_tile_size();
  test_sample_positions();
  test_clear_colours();
  test_framebuffer_descriptor();
  test_framebuffer_refusals();
  test_fragment_job_encoding();
  test_blend_equations();
  test_blend_descriptors();
  test_clear_on_model();
  if (g_failed) {
    printf("MaliValhallJmRenderStateTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmRenderStateTest: all passed\n");
  return 0;
}
