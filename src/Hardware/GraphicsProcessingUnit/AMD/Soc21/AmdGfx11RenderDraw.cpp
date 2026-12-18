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

// AmdGfx11Rings::draw: a draw of the graphics device on the graphics ring (AmdGfx11Draw.hpp says what a request is).
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11RingsDetail.hpp"

namespace hardware {

using namespace gfx11;

namespace {

constexpr uint64_t kRenderTimeoutUs = 2000000;   // two seconds: a draw of a big target with heavy shaders, far above what one should take
constexpr uint32_t kChunk = 256;                  // pixels converted at a time between the views and the window

// Rows of 0xAARRGGBB pixels (with `rgba`: words already in R, G, B, A byte order) into the block as R, G, B, A bytes with `pitch` pixels a row.
void put_pixels(const AmdCarveOut& memory, const AmdCarveOut::Block& block, uint64_t offset, ArrayView<const uint32_t> pixels, uint32_t width,
                uint32_t height, uint32_t pitch, bool rgba) {
  // (the conversion as a mask: none for words already in the card's order)
  const uint32_t convert = rgba ? 0u : ~0u;
  uint32_t chunk[kChunk];
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; x += kChunk) {
      const uint32_t n = width - x < kChunk ? width - x : kChunk;
      const uint64_t from = uint64_t{y} * width + x;
      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t p = pixels[from + i];
        chunk[i] = (argb_to_rgba(p) & convert) | (p & ~convert);
      }
      memory.write_bytes(block, offset + (uint64_t{y} * pitch + x) * 4, bytes_of(chunk).subview(0, uint64_t{n} * 4));
    }
  }
}

// The other way: the block's rows into the view, inside the rectangle only (the rest of the view is what the caller had).
void get_pixels(const AmdCarveOut& memory, const AmdCarveOut::Block& block, uint64_t offset, ArrayView<uint32_t> pixels, uint32_t width, uint32_t pitch,
                uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, bool rgba) {
  const uint32_t convert = rgba ? 0u : ~0u;
  uint32_t chunk[kChunk];
  for (uint32_t y = y0; y < y0 + h; ++y) {
    for (uint32_t x = x0; x < x0 + w; x += kChunk) {
      const uint32_t n = x0 + w - x < kChunk ? x0 + w - x : kChunk;
      memory.read_bytes(block, offset + (uint64_t{y} * pitch + x) * 4, bytes_of(chunk).subview(0, uint64_t{n} * 4));
      const uint64_t to = uint64_t{y} * width + x;
      for (uint32_t i = 0; i < n; ++i) pixels[to + i] = (rgba_to_argb(chunk[i]) & convert) | (chunk[i] & ~convert);
    }
  }
}

}  // namespace

AmdGfx11Rings::Error AmdGfx11Rings::draw(const Gfx11DrawRequest& r) {
  if (!gfx_on_) [[unlikely]] return Error::BadState;
  Gfx11DrawLayout layout;
  if (!layout.compute(r)) [[unlikely]] return Error::BadState;
  if (!render_memory_.valid()) render_memory_ = memory_.allocate(kRenderBytes, 0x10000);
  if (!render_memory_.valid() || layout.bytes > render_memory_.bytes) [[unlikely]] return Error::NoMemory;
  const AmdCarveOut::Block& m = render_memory_;
  const uint64_t base = m.mc;

  // The data.
  memory_.write_bytes(m, layout.vertex_code, words_as_bytes(r.vertex_code));
  memory_.write_bytes(m, layout.pixel_code, words_as_bytes(r.pixel_code));
  if (!r.constants.empty())
    memory_.write_bytes(m, layout.constants, floats_as_bytes(r.constants));
  uint32_t table[rdna3::abi::kTableBytes / 4];
  build_descriptor_table(r, layout, base, ArrayView<uint32_t>(table, rdna3::abi::kTableBytes / 4));
  memory_.write_bytes(m, layout.table, words_as_bytes(ArrayView<const uint32_t>(table, rdna3::abi::kTableBytes / 4)));
  memory_.write_bytes(m, layout.vertices, r.vertices.subview(0, uint64_t{r.vertex_count} * r.vertex_stride));
  for (uint32_t n = 0; n < r.target_count; ++n)
    put_pixels(memory_, m, layout.targets[n], ArrayView<const uint32_t>(r.targets[n].data(), r.targets[n].size()), r.width, r.height, layout.target_pitch,
               r.target_rgba[n]);
  for (uint32_t i = 0; i < rdna3::abi::kMaxSamplers; ++i)
    if (r.pixel_info.samplers_used >> i & 1)
      put_pixels(memory_, m, layout.textures[i], r.textures[i].pixels, r.textures[i].width, r.textures[i].height, layout.texture_pitch[i],
                 r.textures[i].rgba);
  const uint32_t sequence = ++render_sequence_;
  memory_.write32(m, layout.fence, sequence - 1);

  uint32_t stream[kMaxStreamDwords];
  const uint32_t dwords = build_draw_stream(r, layout, base, ArrayView<uint32_t>(stream, kMaxStreamDwords));
  if (dwords == 0) [[unlikely]] return Error::BadState;

  // The caches first (gfx_v11_0_emit_mem_sync: the CPU wrote through the window), then the stream, then the fence once the colour caches
  // and GL2 are written back (CACHE_FLUSH_AND_INV_TS_EVENT at the end of the pipe).
  constexpr uint32_t kGcrCntl = 1u << 14 | 1u << 15 | 1u << 5 | 1u << 4 | 1u << 9 | 1u << 8 | 1u << 7 | 1u << 0;
  emit(gfx_, packet3(kOpAcquireMem, 6));
  emit(gfx_, 0);
  emit(gfx_, 0xFFFFFFFFu);
  emit(gfx_, 0x00FFFFFFu);
  emit(gfx_, 0);
  emit(gfx_, 0);
  emit(gfx_, 0x0000000Au);
  emit(gfx_, kGcrCntl);
  for (uint32_t i = 0; i < dwords; ++i) emit(gfx_, stream[i]);
  const uint64_t fence = base + layout.fence;
  emit(gfx_, packet3(kOpReleaseMem, 6));
  emit(gfx_, 1u << 22 | 1u << 21 | 1u << 13 | 1u << 12 | 3u << 25 | 0x14u | 5u << 8);
  emit(gfx_, 1u << 29);
  emit(gfx_, lo(fence));
  emit(gfx_, hi(fence));
  emit(gfx_, sequence);
  emit(gfx_, 0);
  emit(gfx_, 0);
  commit(gfx_);
  if (!poll(kRenderTimeoutUs, [&] { return memory_.read32(m, layout.fence) == sequence; })) [[unlikely]] return Error::Timeout;
  ++render_draws_;

  // The targets back, inside the scissor (outside it the draw changed nothing).
  for (uint32_t n = 0; n < r.target_count; ++n)
    get_pixels(memory_, m, layout.targets[n], r.targets[n], r.width, layout.target_pitch, r.scissor_x, r.scissor_y, r.scissor_width, r.scissor_height,
               r.target_rgba[n]);
  return Error::None;
}

}  // namespace hardware
