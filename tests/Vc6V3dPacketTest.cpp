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

// The generated packet tables and the checked encoder, decoder and validator (docs/Hardware/Broadcom/VideoCoreVIandVII.Packets.md). Golden bytes are
// worked out by hand from the tables (the working is in the comments); every layout of both versions is encoded with random valid values and read
// back; a list is checked at every truncated prefix and with every single bit flipped.
#include <stdio.h>
#include <stdint.h>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPacketCodec.hpp"

using namespace hardware::vc6_v3d;
using namespace hardware::vc6_v3d::cl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool bytes_are(const uint8_t* got, std::initializer_list<uint8_t> want) {
  uint32_t i = 0;
  for (uint8_t w : want) {
    if (got[i] != w) {
      printf("  byte %u: 0x%02x, want 0x%02x\n", i, got[i], w);
      return false;
    }
    ++i;
  }
  return true;
}

CodecError enc(uint32_t version, uint16_t layout, std::initializer_list<FieldValue> values, uint8_t* out, uint32_t room = 64) {
  return encode(version, layout, ArrayView<const FieldValue>(values.begin(), values.size()), ByteView(out, room));
}

void test_tables() {
  // Facts of the document checked against the generated tables (typed here from the document, not from the header).
  CHECK(kLayouts[kHalt].opcode == 0 && kLayouts[kHalt].bytes == 1 && kLayouts[kHalt].field_count == 0);
  CHECK(kLayouts[kStoreTileBufferGeneral].opcode == 29 && kLayouts[kStoreTileBufferGeneral].bytes == 13);
  CHECK(kLayouts[kStoreTileBufferGeneral].list == ListKind::Rendering);
  CHECK(kLayouts[kIndexedPrimList].opcode == 32 && kLayouts[kIndexedPrimList].bytes == 10 && kLayouts[kIndexedPrimList].list == ListKind::Binning);
  CHECK(kLayouts[kClearTileBuffersV42].versions == kVersion42 && kLayouts[kClearRenderTargetsV71].versions == kVersion71);
  CHECK(kLayouts[kClearTileBuffersV42].opcode == 25 && kLayouts[kClearRenderTargetsV71].opcode == 25 && kLayouts[kClearRenderTargetsV71].bytes == 1);
  CHECK(kLayouts[kGlShaderStateRecordV42].opcode == -1 && kLayouts[kGlShaderStateRecordV42].bytes == 36);
  CHECK(kLayouts[kGlShaderStateRecordV71].bytes == 32 && kLayouts[kGlShaderStateAttributeRecord].list == ListKind::Structure);
  CHECK(kLayouts[kTileRenderingModeCfgCommonV42].opcode == 121 && kLayouts[kTileRenderingModeCfgRenderTargetPart3V71].opcode == 121);
  CHECK(kLayouts[kTileListInitialBlockSize].opcode == 126 && kLayouts[kTileListInitialBlockSize].bytes == 2);
  // The 29-bit shader code address: bits 255:227 of the 4.2 record, shift 3.
  const FieldLayout& code = kFields[kLayouts[kGlShaderStateRecordV42].first_field + gl_shader_state_record_v42::kCoordinateShaderCodeAddress];
  CHECK(code.first_bit == 227 && code.bits == 29 && code.kind == FieldKind::Address && code.shift == 3 && code.align == 3);
  // The texture base pointer shares its word with flags in bits 5:0: 64-byte alignment.
  const FieldLayout& base = kFields[kLayouts[kTextureShaderStateV42].first_field + texture_shader_state_v42::kTextureBasePointer];
  CHECK(base.first_bit == 0 && base.bits == 32 && base.shift == 0 && base.align == 6);
  CHECK(memory_format::kUifXor == 5 && output_image_format::kRgba8 == 27 && texture_data_formats::kR10x6 == 118);
  CHECK(version_mask(33) == 0 && version_mask(41) == 0 && version_mask(42) == kVersion42 && version_mask(71) == kVersion71);
  // Every layout exists on 4.2 or 7.1 and its fields lie inside it.
  for (uint16_t i = 0; i < kLayoutCount; ++i) {
    const Layout& l = kLayouts[i];
    CHECK(l.versions != 0 && l.bytes >= 1 && l.bytes <= 64 && l.field_count <= 64);
    for (uint32_t f = 0; f < l.field_count; ++f) {
      const FieldLayout& field = kFields[l.first_field + f];
      CHECK(field.bits >= 1 && field.bits <= 64 && field.first_bit + field.bits <= uint32_t(l.bytes) * 8);
      CHECK(l.opcode < 0 || field.first_bit >= 8);
    }
  }
}

void test_golden() {
  uint8_t b[64] = {};
  // Store Tile Buffer General: buffer RT0 (11:8), UIF XOR 5 (14:12), RGBA8 27 = 0b011011 (25:20), height in UB 0x123 (55:36), height 1080 (71:56),
  // address 0x00100000 (103:72). byte1 = 5 << 4 = 0x50; byte2 = (27 & 0xF) << 4 = 0xB0; byte3 = 27 >> 4 = 0x01; byte4 = (0x123 & 0xF) << 4 = 0x30;
  // byte5 = 0x12; byte6 = 0; bytes 7-8 = 0x438; bytes 9-12 = the address.
  CHECK(enc(42, kStoreTileBufferGeneral,
            {{store_tile_buffer_general::kBufferToStore, 0}, {store_tile_buffer_general::kMemoryFormat, memory_format::kUifXor},
             {store_tile_buffer_general::kOutputImageFormat, output_image_format::kRgba8}, {store_tile_buffer_general::kHeightInUbOrStride, 0x123},
             {store_tile_buffer_general::kHeight, 1080}, {store_tile_buffer_general::kAddress, 0x00100000}},
            b) == CodecError::None);
  CHECK(bytes_are(b, {0x1d, 0x50, 0xB0, 0x01, 0x30, 0x12, 0x00, 0x38, 0x04, 0x00, 0x00, 0x10, 0x00}));
  Decoded d;
  CHECK(decode(42, ListKind::Rendering, ConstByteView(b, 13), &d) == CodecError::None && d.layout == kStoreTileBufferGeneral && d.bytes == 13);
  uint64_t v = 0;
  CHECK(field_value(kStoreTileBufferGeneral, ConstByteView(b, 13), store_tile_buffer_general::kHeightInUbOrStride, &v) && v == 0x123);

  // Tile Binning Mode Cfg 7.1: 1920 x 1080 (minus one: 0x77F at 55:40, 0x437 at 71:56), log2 tile width 2 (18:16) and height 2 (21:19),
  // initial block size 1 (11:10). byte1 = 1 << 2 = 0x04; byte2 = 2 | 2 << 3 = 0x12.
  CHECK(enc(71, kTileBinningModeCfgV71,
            {{tile_binning_mode_cfg_v71::kWidthInPixels, 1920}, {tile_binning_mode_cfg_v71::kHeightInPixels, 1080},
             {tile_binning_mode_cfg_v71::kLog2TileWidth, 2}, {tile_binning_mode_cfg_v71::kLog2TileHeight, 2},
             {tile_binning_mode_cfg_v71::kTileAllocationInitialBlockSize, 1}},
            b) == CodecError::None);
  CHECK(bytes_are(b, {0x78, 0x04, 0x12, 0x00, 0x00, 0x7F, 0x07, 0x37, 0x04}));
  CHECK(field_value(kTileBinningModeCfgV71, ConstByteView(b, 9), tile_binning_mode_cfg_v71::kWidthInPixels, &v) && v == 1920);
  // The ratio rule: width = height or height + 1.
  CHECK(enc(71, kTileBinningModeCfgV71, {{tile_binning_mode_cfg_v71::kLog2TileWidth, 3}, {tile_binning_mode_cfg_v71::kLog2TileHeight, 2}}, b) ==
        CodecError::None);
  CHECK(enc(71, kTileBinningModeCfgV71, {{tile_binning_mode_cfg_v71::kLog2TileWidth, 3}, {tile_binning_mode_cfg_v71::kLog2TileHeight, 1}}, b) ==
        CodecError::TileRatio);
  CHECK(enc(71, kTileBinningModeCfgV71, {{tile_binning_mode_cfg_v71::kLog2TileWidth, 1}, {tile_binning_mode_cfg_v71::kLog2TileHeight, 2}}, b) ==
        CodecError::TileRatio);
  CHECK(enc(71, kTileRenderingModeCfgCommonV71, {{tile_rendering_mode_cfg_common_v71::kLog2TileWidth, 0},
                                                 {tile_rendering_mode_cfg_common_v71::kLog2TileHeight, 1}}, b) == CodecError::TileRatio);
  // The inline value list of the log2 fields (0-3) in a 3-bit field.
  CHECK(enc(71, kTileBinningModeCfgV71, {{tile_binning_mode_cfg_v71::kLog2TileWidth, 4}, {tile_binning_mode_cfg_v71::kLog2TileHeight, 4}}, b) ==
        CodecError::NotInEnumeration);

  // Tile Rendering Mode Cfg (Common) 4.2: sub-id 0 in 11:8, 2 render targets (15:12 = 1), 1920 (31:16, not minus one), 1080 (47:32).
  CHECK(enc(42, kTileRenderingModeCfgCommonV42, {{tile_rendering_mode_cfg_common_v42::kNumberOfRenderTargets, 2},
                                                 {tile_rendering_mode_cfg_common_v42::kImageWidthPixels, 1920},
                                                 {tile_rendering_mode_cfg_common_v42::kImageHeightPixels, 1080}}, b) == CodecError::None);
  CHECK(bytes_are(b, {0x79, 0x10, 0x80, 0x07, 0x38, 0x04, 0x00, 0x00, 0x00}));
  // A sub-id other than its fixed value is refused; the same value is accepted.
  CHECK(enc(42, kTileRenderingModeCfgCommonV42, {{tile_rendering_mode_cfg_common_v42::kSubId, 1}}, b) == CodecError::FixedField);
  CHECK(enc(42, kTileRenderingModeCfgCommonV42, {{tile_rendering_mode_cfg_common_v42::kSubId, 0}}, b) == CodecError::None);

  // Point size 1.0f: an IEEE single in bits 39:8.
  CHECK(enc(42, kPointSize, {{point_size::kPointSize, 0x3F800000}}, b) == CodecError::None && bytes_are(b, {0x68, 0x00, 0x00, 0x80, 0x3F}));
  // Depth Offset: f187 factor in 23:8 and units in 39:24 (the low halves truncated).
  CHECK(enc(42, kDepthOffset, {{depth_offset::kDepthOffsetFactor, 0x3F80FFFF}, {depth_offset::kDepthOffsetUnits, 0xBF800000}}, b) == CodecError::None);
  CHECK(bytes_are(b, {0x6a, 0x80, 0x3F, 0x80, 0xBF}));
  CHECK(field_value(kDepthOffset, ConstByteView(b, 9), depth_offset::kDepthOffsetFactor, &v) && v == 0x3F800000);
  // Branch: the 32-bit address in bytes 1-4.
  CHECK(enc(71, kBranch, {{branch::kAddress, 0xDEADBEEF}}, b) == CodecError::None && bytes_are(b, {0x10, 0xEF, 0xBE, 0xAD, 0xDE}));
}

void test_encode_errors() {
  uint8_t b[64] = {};
  CHECK(enc(41, kHalt, {}, b) == CodecError::UnsupportedVersion);
  CHECK(enc(33, kHalt, {}, b) == CodecError::UnsupportedVersion);
  CHECK(enc(42, kLayoutCount, {}, b) == CodecError::NoSuchLayout);
  CHECK(enc(71, kClearTileBuffersV42, {}, b) == CodecError::WrongVersion);
  CHECK(enc(42, kClearRenderTargetsV71, {}, b) == CodecError::WrongVersion);
  CHECK(enc(42, kBranch, {{1, 0}}, b) == CodecError::NoSuchField);
  CHECK(enc(42, kBranch, {{branch::kAddress, 0}, {branch::kAddress, 4}}, b) == CodecError::DuplicateField);
  CHECK(enc(42, kBranch, {{branch::kAddress, 0x100000000ull}}, b) == CodecError::OutOfRange);
  CHECK(enc(42, kNumberOfLayers, {{number_of_layers::kNumberOfLayers, 0}}, b) == CodecError::OutOfRange);    // minus one: 1 .. 256
  CHECK(enc(42, kNumberOfLayers, {{number_of_layers::kNumberOfLayers, 256}}, b) == CodecError::None && b[1] == 255);
  CHECK(enc(42, kNumberOfLayers, {{number_of_layers::kNumberOfLayers, 257}}, b) == CodecError::OutOfRange);
  CHECK(enc(42, kStoreTileBufferGeneral, {{store_tile_buffer_general::kHeight, 0x10000}}, b) == CodecError::OutOfRange);
  CHECK(enc(42, kClearTileBuffersV42, {{clear_tile_buffers_v42::kClearZStencilBuffer, 2}}, b) == CodecError::OutOfRange);
  // Enumerations: a value not in Output Image Format, and render target 4 to store (7.1 only).
  CHECK(enc(42, kStoreTileBufferGeneral, {{store_tile_buffer_general::kOutputImageFormat, 37}}, b) == CodecError::NotInEnumeration);
  CHECK(enc(42, kStoreTileBufferGeneral, {{store_tile_buffer_general::kBufferToStore, 4}}, b) == CodecError::NotInEnumeration);
  CHECK(enc(71, kStoreTileBufferGeneral, {{store_tile_buffer_general::kBufferToStore, 4}}, b) == CodecError::None);
  CHECK(enc(71, kStoreTileBufferGeneral, {{store_tile_buffer_general::kBufferToStore, 12}}, b) == CodecError::NotInEnumeration);
  // The attribute record's type list has no 0: it must be given.
  CHECK(enc(42, kGlShaderStateAttributeRecord, {}, b) == CodecError::MissingField);
  CHECK(enc(42, kGlShaderStateAttributeRecord, {{gl_shader_state_attribute_record::kType, 2}}, b) == CodecError::None);
  // Addresses: 29-bit (8-byte aligned), and the texture base pointer under five flag fields (64-byte aligned).
  CHECK(enc(42, kGlShaderStateRecordV42, {{gl_shader_state_record_v42::kVertexShaderCodeAddress, 0x1004}}, b) == CodecError::Misaligned);
  CHECK(enc(42, kGlShaderStateRecordV42, {{gl_shader_state_record_v42::kVertexShaderCodeAddress, 0x1008},
                                          {gl_shader_state_record_v42::kVertexShaderPropagateNans, 1}}, b) == CodecError::None);
  // Bytes 20-23 hold the address word with the flags in its low bits: 0x1008 | 4 (propagate NaNs is bit 162 = bit 2 of byte 20).
  CHECK(b[20] == 0x0C && b[21] == 0x10 && b[22] == 0 && b[23] == 0);
  uint64_t v = 0;
  CHECK(field_value(kGlShaderStateRecordV42, ConstByteView(b, 36), gl_shader_state_record_v42::kVertexShaderCodeAddress, &v) && v == 0x1008);
  CHECK(enc(42, kTextureShaderStateV42, {{texture_shader_state_v42::kTextureBasePointer, 0x20}}, b) == CodecError::Misaligned);
  CHECK(enc(42, kTextureShaderStateV42, {{texture_shader_state_v42::kTextureBasePointer, 0x40}, {texture_shader_state_v42::kSrgb, 1}}, b) ==
        CodecError::None && b[0] == 0x48);
  // Signed fields (TMU Config Parameter 2, Offset S: 4-bit two's complement).
  CHECK(enc(42, kTmuConfigParameter2V42, {{tmu_config_parameter_2_v42::kOffsetS, uint64_t(int64_t(-8))}}, b) == CodecError::None && b[1] == 0x08);
  CHECK(field_value(kTmuConfigParameter2V42, ConstByteView(b, 4), tmu_config_parameter_2_v42::kOffsetS, &v) && int64_t(v) == -8);
  CHECK(enc(42, kTmuConfigParameter2V42, {{tmu_config_parameter_2_v42::kOffsetS, uint64_t(int64_t(-9))}}, b) == CodecError::OutOfRange);
  CHECK(enc(42, kTmuConfigParameter2V42, {{tmu_config_parameter_2_v42::kOffsetS, 7}}, b) == CodecError::None);
  CHECK(enc(42, kTmuConfigParameter2V42, {{tmu_config_parameter_2_v42::kOffsetS, 8}}, b) == CodecError::OutOfRange);
  // No room: nothing written.
  uint8_t small[4] = {0xAA, 0xAA, 0xAA, 0xAA};
  CHECK(enc(42, kBranch, {{branch::kAddress, 0}}, small, 4) == CodecError::ShortBuffer && small[0] == 0xAA);
  CHECK(!field_value(kBranch, ConstByteView(b, 4), branch::kAddress, &v) && !field_value(kBranch, ConstByteView(b, 5), 1, &v));
}

// A random value the encoder must accept for field `f` of a layout on `mask`.
uint64_t random_value(std::mt19937_64& rng, const FieldLayout& f, uint8_t mask) {
  if (f.fixed) return f.fixed_value;
  if (f.enumeration != kNoEnum) {
    const EnumLayout& e = kEnums[f.enumeration];
    std::vector<uint64_t> ok;
    for (uint32_t i = 0; i < e.count; ++i)
      if (kEnumValues[e.first + i].versions & mask) ok.push_back(kEnumValues[e.first + i].value);
    return ok[rng() % ok.size()];
  }
  const uint64_t mask_bits = f.bits >= 64 ? ~0ull : (1ull << f.bits) - 1;
  switch (f.kind) {
    case FieldKind::Bool: return rng() & 1;
    case FieldKind::Int:
    case FieldKind::FixedSigned: {
      const int64_t limit = int64_t(1) << (f.bits - 1);
      return uint64_t(int64_t(rng() % uint64_t(2 * limit)) - limit);
    }
    case FieldKind::Address: return (rng() & 0xFFFFFFFFull) & ~((1ull << f.align) - 1);
    case FieldKind::Float:
    case FieldKind::F187: return rng() & 0xFFFFFFFFull;
    default: return f.minus_one ? (rng() & mask_bits) + 1 : rng() & mask_bits;
  }
}

void test_every_layout() {
  std::mt19937_64 rng(42);
  for (uint32_t version : {42u, 71u}) {
    const uint8_t mask = version_mask(version);
    for (uint16_t id = 0; id < kLayoutCount; ++id) {
      const Layout& l = kLayouts[id];
      if (!(l.versions & mask)) continue;
      for (int round = 0; round < 20; ++round) {
        std::vector<FieldValue> values;
        for (uint32_t f = 0; f < l.field_count; ++f) values.push_back({uint8_t(f), random_value(rng, kFields[l.first_field + f], mask)});
        // The 7.1 tile ratio: pick the width from the height.
        if (id == kTileBinningModeCfgV71 || id == kTileRenderingModeCfgCommonV71) {
          const uint8_t wf = id == kTileBinningModeCfgV71 ? uint8_t(tile_binning_mode_cfg_v71::kLog2TileWidth)
                                                          : uint8_t(tile_rendering_mode_cfg_common_v71::kLog2TileWidth);
          const uint8_t hf = id == kTileBinningModeCfgV71 ? uint8_t(tile_binning_mode_cfg_v71::kLog2TileHeight)
                                                          : uint8_t(tile_rendering_mode_cfg_common_v71::kLog2TileHeight);
          const uint64_t h = rng() % 3;
          values[hf].value = h;
          values[wf].value = h + (rng() & 1);
        }
        uint8_t b[64] = {};
        const CodecError e = encode(version, id, ArrayView<const FieldValue>(values.data(), values.size()), ByteView(b, sizeof(b)));
        CHECK(e == CodecError::None);
        if (e != CodecError::None) {
          printf("  %s on %u: %s\n", l.name, version, codec_error_name(e));
          break;
        }
        CHECK(check_layout(version, id, ConstByteView(b, l.bytes)) == CodecError::None);
        if (l.opcode >= 0) {
          Decoded d;
          CHECK(decode(version, l.list, ConstByteView(b, l.bytes), &d) == CodecError::None && d.layout == id && d.bytes == l.bytes);
        }
        for (uint32_t f = 0; f < l.field_count; ++f) {
          const FieldLayout& field = kFields[l.first_field + f];
          uint64_t got = 0;
          CHECK(field_value(id, ConstByteView(b, l.bytes), uint8_t(f), &got));
          uint64_t want = values[f].value;
          if (field.kind == FieldKind::F187) want &= 0xFFFF0000u;
          if (field.kind == FieldKind::Address) got &= ~((1ull << field.align) - 1);   // the fields under the word read back with it
          if (got != want) {
            printf("  %s.%s on %u: 0x%llx, want 0x%llx\n", l.name, field.name, version, (unsigned long long)got, (unsigned long long)want);
            CHECK(got == want);
          }
        }
      }
    }
  }
}

// A rendering list as the RCL builder will write it on 4.2: common config, one clear-colour part, a tile list base, a store, end of tile.
std::vector<uint8_t> sample_list(uint32_t version) {
  std::vector<uint8_t> bytes(256);
  Writer w(version, ByteView(bytes.data(), bytes.size()));
  if (version == 42) {
    w.emit(kTileRenderingModeCfgCommonV42, {{tile_rendering_mode_cfg_common_v42::kNumberOfRenderTargets, 1},
                                            {tile_rendering_mode_cfg_common_v42::kImageWidthPixels, 640},
                                            {tile_rendering_mode_cfg_common_v42::kImageHeightPixels, 480}});
    w.emit(kTileRenderingModeCfgClearColorsPart1V42);
  } else {
    w.emit(kTileRenderingModeCfgCommonV71, {{tile_rendering_mode_cfg_common_v71::kNumberOfRenderTargets, 1},
                                            {tile_rendering_mode_cfg_common_v71::kImageWidthPixels, 640},
                                            {tile_rendering_mode_cfg_common_v71::kImageHeightPixels, 480},
                                            {tile_rendering_mode_cfg_common_v71::kLog2TileWidth, 3},
                                            {tile_rendering_mode_cfg_common_v71::kLog2TileHeight, 2}});
    w.emit(kTileRenderingModeCfgRenderTargetPart1V71);
  }
  w.emit(kMulticoreRenderingTileListSetBase, {{multicore_rendering_tile_list_set_base::kAddress, 0x40000}});
  w.emit(kTileCoordinatesImplicit);
  w.emit(kEndOfLoads);
  w.emit(kStoreTileBufferGeneral, {{store_tile_buffer_general::kAddress, 0x80000}, {store_tile_buffer_general::kMemoryFormat, memory_format::kRaster},
                                   {store_tile_buffer_general::kOutputImageFormat, output_image_format::kRgba8},
                                   {store_tile_buffer_general::kHeightInUbOrStride, 2560}});
  w.emit(kEndOfTileMarker);
  w.emit(kEndOfRendering);
  CHECK(w.ok());
  if (!w.ok()) printf("  sample list %u: %s at layout %u\n", version, codec_error_name(w.error()), w.failed_layout());
  bytes.resize(w.size());
  return bytes;
}

void test_lists() {
  for (uint32_t version : {42u, 71u}) {
    const std::vector<uint8_t> list = sample_list(version);
    const ListCheck whole = check_control_list(version, ListKind::Rendering, ConstByteView(list.data(), list.size()));
    CHECK(whole.error == CodecError::None && whole.packets == 8 && whole.offset == list.size());
    // Packet boundaries, for the truncation rule.
    std::vector<uint64_t> ends;
    uint64_t at = 0;
    while (at < list.size()) {
      Decoded d;
      CHECK(decode(version, ListKind::Rendering, ConstByteView(list.data() + at, list.size() - at), &d) == CodecError::None);
      at += d.bytes;
      ends.push_back(at);
    }
    // Every truncated prefix: accepted exactly at a packet boundary, otherwise Truncated at the start of the cut packet.
    for (uint64_t n = 0; n < list.size(); ++n) {
      const ListCheck c = check_control_list(version, ListKind::Rendering, ConstByteView(list.data(), n));
      bool boundary = n == 0;
      for (uint64_t e : ends) boundary = boundary || e == n;
      if (boundary) {
        CHECK(c.error == CodecError::None);
      } else {
        CHECK(c.error == CodecError::Truncated && c.offset < n);
      }
    }
    // Which bits of the list belong to a field or an opcode (from the layouts of the packets as decoded).
    std::vector<uint8_t> covered(list.size(), 0);
    at = 0;
    while (at < list.size()) {
      Decoded d;
      if (decode(version, ListKind::Rendering, ConstByteView(list.data() + at, list.size() - at), &d) != CodecError::None) break;
      const Layout& l = kLayouts[d.layout];
      covered[at] = 0xFF;
      for (uint32_t f = 0; f < l.field_count; ++f) {
        const FieldLayout& field = kFields[l.first_field + f];
        for (uint32_t bit = field.first_bit; bit < field.first_bit + field.bits; ++bit) covered[at + bit / 8] |= uint8_t(1u << (bit % 8));
      }
      at += d.bytes;
    }
    // Every single bit flip: never out of bounds (ASan); a flipped reserved bit or sub-id is always caught; when accepted every packet still checks.
    uint32_t rejected = 0, total = 0;
    std::vector<uint8_t> flipped(list);
    for (uint64_t byte = 0; byte < list.size(); ++byte)
      for (uint32_t bit = 0; bit < 8; ++bit) {
        flipped[byte] ^= uint8_t(1u << bit);
        const ListCheck c = check_control_list(version, ListKind::Rendering, ConstByteView(flipped.data(), flipped.size()));
        ++total;
        if (c.error != CodecError::None) {
          ++rejected;
        } else {
          CHECK(covered[byte] & (1u << bit));
          uint64_t p = 0;
          while (p < flipped.size()) {
            Decoded d;
            if (decode(version, ListKind::Rendering, ConstByteView(flipped.data() + p, flipped.size() - p), &d) != CodecError::None) {
              CHECK(false);
              break;
            }
            CHECK(check_layout(version, d.layout, ConstByteView(flipped.data() + p, d.bytes)) == CodecError::None);
            p += d.bytes;
          }
        }
        flipped[byte] ^= uint8_t(1u << bit);
      }
    CHECK(rejected > 0 && rejected < total);
    // The rules one by one.
    uint8_t b[16] = {};
    CHECK(enc(version, kStoreTileBufferGeneral, {}, b) == CodecError::None);
    b[3] |= 0x20;   // bit 29: between R/B swap (28) and the stride (36): reserved
    Decoded d;
    CHECK(decode(version, ListKind::Rendering, ConstByteView(b, 13), &d) == CodecError::ReservedBits);
    CHECK(enc(version, kStoreTileBufferGeneral, {}, b) == CodecError::None);
    b[2] = uint8_t((b[2] & 0x0F) | (5 << 4));   // Output Image Format 37 (0b100101): not in the enumeration
    b[3] = uint8_t((b[3] & ~0x03) | 2);
    CHECK(decode(version, ListKind::Rendering, ConstByteView(b, 13), &d) == CodecError::NotInEnumeration);
    CHECK(enc(version, kStoreTileBufferGeneral, {}, b) == CodecError::None);
    CHECK(decode(version, ListKind::Binning, ConstByteView(b, 13), &d) == CodecError::WrongList);
    CHECK(decode(version, ListKind::Either, ConstByteView(b, 13), &d) == CodecError::None);
    CHECK(enc(version, kIndexedPrimList, {}, b) == CodecError::None);
    CHECK(decode(version, ListKind::Rendering, ConstByteView(b, 10), &d) == CodecError::WrongList);
    CHECK(decode(version, ListKind::Binning, ConstByteView(b, 10), &d) == CodecError::None);
    b[0] = 2;
    CHECK(decode(version, ListKind::Either, ConstByteView(b, 1), &d) == CodecError::UnknownOpcode);
    b[0] = 121;
    b[1] = 0x0F;   // sub-id 15: no 4.2 or 7.1 layout
    for (uint32_t i = 2; i < 9; ++i) b[i] = 0;
    CHECK(decode(version, ListKind::Rendering, ConstByteView(b, 9), &d) == CodecError::BadSubId);
    CHECK(decode(version, ListKind::Rendering, ConstByteView(b, 0), &d) == CodecError::Truncated);
  }
  // Opcode 25 differs per version: Clear Tile Buffers (2 bytes) on 4.2, Clear Render Targets (1 byte) on 7.1.
  const uint8_t clear[2] = {25, 0x03};
  Decoded d;
  CHECK(decode(42, ListKind::Rendering, ConstByteView(clear, 2), &d) == CodecError::None && d.layout == kClearTileBuffersV42 && d.bytes == 2);
  CHECK(decode(71, ListKind::Rendering, ConstByteView(clear, 2), &d) == CodecError::None && d.layout == kClearRenderTargetsV71 && d.bytes == 1);
  CHECK(decode(41, ListKind::Rendering, ConstByteView(clear, 2), &d) == CodecError::UnsupportedVersion);
  // 7.1-only packet on 4.2.
  const uint8_t bounds[9] = {93};
  CHECK(decode(42, ListKind::Either, ConstByteView(bounds, 9), &d) == CodecError::UnknownOpcode);
  CHECK(decode(71, ListKind::Either, ConstByteView(bounds, 9), &d) == CodecError::None && d.layout == kDepthBoundsTestLimitsV71);
  // The writer: a short buffer sticks.
  uint8_t small[6] = {};
  Writer w(42, ByteView(small, sizeof(small)));
  CHECK(w.emit(kBranch, {{branch::kAddress, 0x1000}}) && w.size() == 5);
  CHECK(!w.emit(kBranch, {{branch::kAddress, 0x1000}}) && w.error() == CodecError::ShortBuffer && w.failed_layout() == kBranch);
  CHECK(!w.emit(kHalt) && w.size() == 5);
  Writer bad(42, ByteView(small, sizeof(small)));
  CHECK(!bad.emit(kClearRenderTargetsV71) && bad.error() == CodecError::WrongVersion && bad.size() == 0);
}

}  // namespace

int main() {
  test_tables();
  test_golden();
  test_encode_errors();
  test_every_layout();
  test_lists();
  if (g_failed) {
    printf("Vc6V3dPacketTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dPacketTest: all passed\n");
  return 0;
}
