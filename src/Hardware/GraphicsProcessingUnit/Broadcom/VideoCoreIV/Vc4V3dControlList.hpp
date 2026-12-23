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

// Control-list packets (docs/Hardware/Broadcom/VideoCoreIV.Packets.md): a writer for the lists the unit builds itself (the rendering list of
// section 10.4, the binning lists of its own draws) and the field access the job validator of section 10.6 reads user lists with.
//
// Every packet is its one-byte opcode followed by a little-endian payload whose fields sit at the bit positions of the generated tables
// (Vc4V3dPackets.hpp); the writer places every value through those tables, so the encoding cannot drift from the document. A value that does not
// fit its field, or an address that breaks the packet's alignment, makes the writer fail: ok() turns false and stays false, and nothing more is
// appended (the caller checks once at the end). Memory running out fails it the same way.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dPackets.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_v3d {

// Payload bit access. `payload` is the bytes after the opcode. get: empty-safe (a field that does not lie inside reads as 0 and `*ok` turns false).
// set: false (nothing written) when the field does not lie inside or the value does not fit its width.
[[nodiscard]] uint64_t packet_field_get(ConstByteView payload, packet::Field field, bool* ok = nullptr);
[[nodiscard]] bool packet_field_set(ByteView payload, packet::Field field, uint64_t value);
// The length of a packet with its opcode byte (0: the description has no such packet).
constexpr uint8_t packet_length(uint8_t code) { return packet::kLengthByCode[code]; }

// Flag words of the load/store packets (Packets.md note 4 and 5), as the address word's low four bits.
inline constexpr uint32_t kFullResDisableColor = 1u << 0;     // 26/27: colour not written / read
inline constexpr uint32_t kFullResDisableZStencil = 1u << 1;  // 26/27: Z/stencil not written / read
inline constexpr uint32_t kFullResDisableClear = 1u << 2;     // 26: the store does not clear
inline constexpr uint32_t kFullResEof = 1u << 3;              // 26: last tile of the frame
inline constexpr uint32_t kGeneralEof = 1u << 3;              // 28: last tile of frame, in the address word
// The low 16 payload bits of 28/29 (buffer, format, mode, pixel format, clear disables).
inline constexpr uint16_t kGeneralDisableColorClear = 1u << 13;
inline constexpr uint16_t kGeneralDisableZStencilClear = 1u << 14;
inline constexpr uint16_t kGeneralDisableVgMaskClear = 1u << 15;
inline constexpr uint16_t kGeneralBufferNone = 0, kGeneralBufferColor = 1, kGeneralBufferZStencil = 2, kGeneralBufferZ = 3, kGeneralBufferVgMask = 4;

// The flag byte of TILE_BINNING_MODE_CONFIG (payload byte 14, bits 112..119) and the flag word of TILE_RENDERING_MODE_CONFIG (payload bytes 8-9,
// bits 64..79), relative to their first bit.
inline constexpr uint8_t kBinMsaa4x = 1u << 0, kBin64BitColor = 1u << 1, kBinAutoInitTsda = 1u << 2, kBinDoubleBuffer = 1u << 7;
inline constexpr uint8_t kBinInitialBlock32 = 0u << 3, kBinBlock128 = 2u << 5;
inline constexpr uint16_t kRenderMsaa4x = 1u << 0, kRender64BitColor = 1u << 1;
inline constexpr uint32_t kRenderColorFormatShift = 2, kRenderDecimateShift = 4, kRenderMemoryFormatShift = 6;
inline constexpr uint16_t kRenderColorBgr565Dithered = 0, kRenderColorRgba8888 = 1, kRenderColorBgr565 = 2;

class Vc4V3dControlList {
 public:
  explicit Vc4V3dControlList(allocators::IAllocator& allocator) : bytes_(allocator) {}

  bool ok() const { return ok_; }
  ConstByteView bytes() const { return bytes_.view(); }
  uint64_t size() const { return bytes_.size(); }
  void clear() {
    bytes_.clear();
    ok_ = true;
  }
  // Rewrites the 32-bit little-endian word at `offset` (an address filled in late).
  [[nodiscard]] bool patch32(uint64_t offset, uint32_t value) { return ok_ && bytes_.patch32(offset, value); }

  // Any packet of the description: its payload must be exactly length - 1 bytes.
  void packet(uint8_t code, ConstByteView payload);

  void halt() { bare(packet::kHalt); }
  void nop() { bare(packet::kNop); }
  void flush() { bare(packet::kFlush); }
  void flush_all() { bare(packet::kFlushAll); }
  void start_tile_binning() { bare(packet::kStartTileBinning); }
  void increment_semaphore() { bare(packet::kIncrementSemaphore); }
  void wait_on_semaphore() { bare(packet::kWaitOnSemaphore); }
  void branch(uint32_t address);
  void branch_to_sub_list(uint32_t address);
  void return_from_sub_list() { bare(packet::kReturnFromSubList); }

  void store_ms_tile_buffer() { bare(packet::kStoreMsTileBuffer); }
  void store_ms_tile_buffer_and_eof() { bare(packet::kStoreMsTileBufferAndEof); }
  // 26 / 27: `address` 16-byte aligned, `flags` the kFullRes* bits (EOF and disable-clear exist only on the store).
  void store_full_res(uint32_t address, uint32_t flags);
  void load_full_res(uint32_t address, uint32_t flags);
  // 28 / 29: `bits` the low 16 payload bits, `address` 16-byte aligned, `flags` the address word's low four bits (EOF on the store only).
  void store_general(uint16_t bits, uint32_t address, uint32_t flags);
  void load_general(uint16_t bits, uint32_t address, uint32_t flags);

  void indexed_primitive(uint32_t mode, uint32_t index_type, uint32_t length, uint32_t address, uint32_t max_index);
  void array_primitive(uint32_t mode, uint32_t length, uint32_t first);
  void primitive_list_format(uint32_t data_type, uint32_t primitive_type);
  // The whole word: record address bits 31:4, extended bit 3, attribute arrays 2:0 (0 means 8).
  void gl_shader_state(uint32_t word);

  void configuration_bits(uint32_t bits);   // 24 bits
  void flat_shade_flags(uint32_t flags);
  void point_size(uint32_t float_bits);
  void line_width(uint32_t float_bits);
  void rht_x_boundary(uint16_t boundary);
  void depth_offset(uint16_t factor, uint16_t units);   // top halves of floats
  void clip_window(uint16_t left, uint16_t bottom, uint16_t width, uint16_t height);
  void viewport_offset(uint16_t x_s12_4, uint16_t y_s12_4);
  void z_clipping(uint32_t min_float_bits, uint32_t max_float_bits);
  void clipper_xy_scaling(uint32_t half_width_bits, uint32_t half_height_bits);
  void clipper_z_scaling(uint32_t scale_bits, uint32_t offset_bits);

  // 112: `flags` the payload byte 14 (kBin* values).
  void tile_binning_mode_config(uint32_t tile_alloc_address, uint32_t tile_alloc_bytes, uint32_t tsda_address, uint8_t width_tiles,
                                uint8_t height_tiles, uint8_t flags);
  // 113: `flags` the payload bytes 8-9 (kRender* values).
  void tile_rendering_mode_config(uint32_t address, uint16_t width, uint16_t height, uint16_t flags);
  void clear_colors(uint64_t color, uint32_t z24, uint8_t vg_mask, uint8_t stencil);
  void tile_coordinates(uint8_t column, uint8_t row);
  void gem_handles(uint32_t buffer0, uint32_t buffer1);

 private:
  void bare(uint8_t code);
  // Starts a packet: the opcode and a zeroed payload, returned for the fields to be set; empty (and failed) when the list has failed already.
  ByteView begin(uint8_t code);
  void set(ByteView payload, packet::Field field, uint64_t value);

  ByteBuffer bytes_;
  bool ok_ = true;
};

}  // namespace hardware::vc4_v3d
