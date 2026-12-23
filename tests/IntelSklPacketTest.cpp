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

// The generated command and structure tables (Gen9Skylake.Commands.md, .Structures.md), the packet field helpers, the command-stream
// walker (with every truncated prefix and every single-bit flip of a stream), and the golden render state batch of section 7.4. The
// expected dwords are encoded by hand from the companions, not by the code under test.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklStructures.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

void test_tables() {
  CHECK(packet::kCommandCount == 229);   // 228 of the companion and MEDIA_POOL_STATE
  for (uint32_t i = 0; i < packet::kCommandCount; ++i) {
    const packet::CommandInfo& c = packet::kCommands[i];
    CHECK((c.header & c.mask) == c.header);
    CHECK(command_identity_mask(c.header) == c.mask);
    if (i > 0) CHECK(packet::kCommands[i - 1].header <= c.header);
    if (i > 0 && packet::kCommands[i - 1].header == c.header) {
      // One header on two engines only.
      CHECK(packet::kCommands[i - 1].engines != 0 && c.engines != 0 && (packet::kCommands[i - 1].engines & c.engines) == 0);
    }
    CHECK(c.bias >= 1 && c.bias <= 2);
    if (c.length_bits == 0) CHECK(c.dwords == 1 && c.bias == 1);
    if (c.length_bits != 0) CHECK((c.mask & ((1u << c.length_bits) - 1)) == 0);
    if (c.dwords != 0 && c.length_bits != 0) CHECK(c.dwords >= c.bias && static_cast<uint32_t>(c.dwords - c.bias) < (1u << c.length_bits));
    // Each command is found again from its own header on its own engine.
    const uint8_t engine = c.engines ? static_cast<uint8_t>(c.engines & (0u - c.engines)) : packet::kRender;
    CHECK(find_command(c.header, engine) == &c);
  }
  // Spot checks against the companion.
  CHECK(packet::PipeControl::kHeader == 0x7A000000u && packet::PipeControl::kDwords == 6 && packet::PipeControl::kLengthBits == 8);
  CHECK(packet::MiFlushDw::kLengthBits == 6 && packet::MiFlushDw::kDwords == 5);
  CHECK(packet::State3dVertexBuffers::kDwords == 0 && packet::State3dVertexBuffers::kGroup0.element_bits == 128);
  CHECK(packet::State3dSoDeclList::kLengthBits == 9 && packet::State3dSamplerPaletteLoad0::kLengthBits == 8);
  CHECK(packet::MiNoop::kLengthBits == 0 && packet::MiNoop::kDwords == 1);
  CHECK(packet::StateBaseAddress::kGeneralStateBaseAddress.dword == 1 && packet::StateBaseAddress::kGeneralStateBaseAddress.shift == 12 &&
        packet::StateBaseAddress::kGeneralStateBaseAddress.bits == 52);
  CHECK(packet::PipeControl::kAddress.dword == 2 && packet::PipeControl::kAddress.shift == 2 && packet::PipeControl::kAddress.bits == 46);
  CHECK(packet::PipeControl::kPostSyncOperationWriteTimestamp == 3);
  CHECK(packet::MediaPoolState::kHeader == 0x70050000u && packet::MediaPoolState::kDwords == 6);
  CHECK(state::VertexBufferState::kDwords == 4 && state::VertexElementState::kDwords == 2 && state::RenderSurfaceState::kDwords == 16);
  CHECK(state::SamplerState::kDwords == 4 && state::CcViewport::kDwords == 2);
  CHECK(enums::PrimTopoType3d::kTrilist == 4 && enums::VertexComponentControl3d::kStore1Fp == 3);
  // URB_VS of 7.4: starting address 4, size field 1, 64 entries = 0x08010040.
  uint32_t urb[2] = {0, 0};
  CHECK(packet_set(ArrayView<uint32_t>(urb), packet::State3dUrbVs::kVsUrbStartingAddress, 4));
  CHECK(packet_set(ArrayView<uint32_t>(urb), packet::State3dUrbVs::kVsUrbEntryAllocationSize, 1));
  CHECK(packet_set(ArrayView<uint32_t>(urb), packet::State3dUrbVs::kVsNumberOfUrbEntries, 64));
  CHECK(urb[1] == 0x08010040u);
}

void test_fields() {
  uint32_t p[6] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
  const ArrayView<uint32_t> v(p);
  // A 46-bit address at dword 2 bit 2 (PIPE_CONTROL): the neighbouring bits are kept.
  CHECK(packet_set(v, packet::PipeControl::kAddress, 0x123456789ABull >> 2));
  CHECK(p[2] == ((0x123456789ABull & 0xFFFFFFFCu) | 3u));
  CHECK(p[3] == (0xFFFF0000u | 0x123u));   // 30 bits in dword 2, the top 16 (address bits 47:32) in dword 3
  uint64_t got = 0;
  CHECK(packet_get(ArrayView<const uint32_t>(v), packet::PipeControl::kAddress, &got) && got == (0x123456789ABull >> 2));
  // A 64-bit field (immediate data at dword 4).
  CHECK(packet_set(v, packet::PipeControl::kImmediateData, 0x0102030405060708ull));
  CHECK(p[4] == 0x05060708u && p[5] == 0x01020304u);
  CHECK(packet_get(ArrayView<const uint32_t>(v), packet::PipeControl::kImmediateData, &got) && got == 0x0102030405060708ull);
  // Too wide, outside the view, bad descriptors.
  CHECK(!packet_set(v, packet::State3dUrbVs::kVsUrbStartingAddress, 128));
  CHECK(!packet_set(v.first(4), packet::PipeControl::kImmediateData, 1));
  CHECK(!packet_set(v, packet::Field{0, 32, 1}, 0));
  CHECK(!packet_set(v, packet::Field{0, 0, 0}, 0));
  CHECK(!packet_set(v, packet::Field{0, 0, 65}, 0));
  CHECK(!packet_get(ArrayView<const uint32_t>(v), packet::Field{5, 31, 2}, &got));
  CHECK(!packet_get(ArrayView<const uint32_t>(v), packet::PipeControl::kAddress, nullptr));
  // A field ending at bit 63 of a 64-bit span starting at bit 31 needs three dwords.
  uint32_t three[3] = {0, 0, 0};
  CHECK(packet_set(ArrayView<uint32_t>(three), packet::Field{0, 31, 64}, ~0ull));
  CHECK(three[0] == 0x80000000u && three[1] == 0xFFFFFFFFu && three[2] == 0x7FFFFFFFu);
  CHECK(!packet_set(ArrayView<uint32_t>(three).first(2), packet::Field{0, 31, 64}, 1));

  // Groups: element 5 of the 128-bit vertex-buffer group, and the 16-bit read lengths of 3DSTATE_CONSTANT_BODY.
  packet::Field f{};
  CHECK(group_field(packet::State3dVertexBuffers::kGroup0, 5, state::VertexBufferState::kVertexBufferIndex, &f));
  CHECK(f.dword == 1 + 5 * 4 && f.shift == 26 && f.bits == 6);
  CHECK(group_field(state::State3dConstantBody::kGroup0, 3, state::State3dConstantBody::kG0ReadLength, &f));
  CHECK(f.dword == 1 && f.shift == 16 && f.bits == 16);
  CHECK(!group_field(state::State3dConstantBody::kGroup0, 4, state::State3dConstantBody::kG0ReadLength, &f));   // fixed count of 4
  CHECK(!group_field(packet::State3dVertexElements::kGroup0, 0, state::VertexBufferState::kBufferSize, &f));    // member too big
  CHECK(!group_field(packet::State3dVertexElements::kGroup0, 0, state::VertexElementState::kValid, nullptr));
}

void test_begin_packet() {
  uint32_t space[8] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  ArrayView<uint32_t> p;
  CHECK(begin_packet<packet::PipeControl>(w, &p) == MemStatus::Ok);
  CHECK(p.size() == 6 && space[0] == 0x7A000004u && w.count() == 6);
  CHECK(begin_packet<packet::MiNoop>(w, &p, 2) == MemStatus::BadArgument);
  CHECK(begin_packet<packet::State3dVertexBuffers>(w, &p, 1) == MemStatus::BadArgument);      // below the bias
  CHECK(begin_packet<packet::State3dVertexBuffers>(w, &p, 2 + 256) == MemStatus::BadArgument); // past the 8-bit field
  CHECK(begin_packet<packet::State3dUrbVs>(w, &p) == MemStatus::Ok);
  CHECK(space[6] == 0x78300000u);
  CHECK(begin_packet<packet::MiNoop>(w, &p) == MemStatus::NoSpace);
  CHECK(!w.ok());
  CHECK(begin_packet<packet::MiNoop>(w, nullptr) == MemStatus::BadArgument);
}

void test_find() {
  // One header, two commands: MEDIA_VFE_STATE on render, MFX_PIPE_MODE_SELECT on video, neither on the blitter.
  const packet::CommandInfo* render = find_command(0x70000007u, packet::kRender);
  const packet::CommandInfo* video = find_command(0x70000003u, packet::kVideo);
  CHECK(render && strcmp(render->name, "MEDIA_VFE_STATE") == 0);
  CHECK(video && strcmp(video->name, "MFX_PIPE_MODE_SELECT") == 0);
  bool other = false;
  CHECK(find_command(0x70000003u, packet::kBlitter, &other) == nullptr && other);
  CHECK(find_command(0x7A000004u, packet::kVideo, &other) == nullptr && other);   // PIPE_CONTROL is render only
  // MI commands on every engine; the identity ignores the bits under the length field.
  const packet::CommandInfo* lri = find_command(0x11001005u, packet::kBlitter);
  CHECK(lri && strcmp(lri->name, "MI_LOAD_REGISTER_IMM") == 0 && command_dwords(*lri, 0x11001005u) == 7);
  CHECK(find_command(0u, packet::kVideo) && strcmp(find_command(0u, packet::kVideo)->name, "MI_NOOP") == 0);
  CHECK(command_dwords(*find_command(0u, packet::kVideo), 0x12345u) == 1);
  CHECK(find_command(0x04000001u, packet::kRender) && strcmp(find_command(0x04000001u, packet::kRender)->name, "MI_ARB_ON_OFF") == 0);
  // Unknown opcodes and reserved command types.
  CHECK(find_command(0x7FFF0000u, packet::kRender, &other) == nullptr && !other);
  CHECK(find_command(0x20000000u, packet::kRender, &other) == nullptr && !other);
  CHECK(find_command(0xE0000000u, packet::kRender) == nullptr);
}

// A stream of known commands: PIPE_CONTROL, MI_LOAD_REGISTER_IMM of two registers, 3DSTATE_VERTEX_BUFFERS with one buffer, MI_NOOP,
// MI_BATCH_BUFFER_END.
constexpr uint32_t kStream[] = {
    0x7A000004u, 0x00100000u, 0, 0, 0, 0,
    0x11000003u, 0x2088u, 0x00020002u, 0x2090u, 0x10001000u,
    0x78080003u, 0x00006000u, 0, 0, 0,
    0x00000000u,
    0x05000000u,
};
constexpr uint32_t kStreamDwords = sizeof(kStream) / sizeof(kStream[0]);

void test_walker() {
  IntelSklCommandWalker walker(ArrayView<const uint32_t>(kStream), packet::kRender);
  WalkedCommand c;
  const char* names[] = {"PIPE_CONTROL", "MI_LOAD_REGISTER_IMM", "3DSTATE_VERTEX_BUFFERS", "MI_NOOP", "MI_BATCH_BUFFER_END"};
  const uint32_t offsets[] = {0, 6, 11, 16, 17};
  uint32_t n = 0;
  while (walker.next(&c)) {
    CHECK(n < 5 && strcmp(c.info->name, names[n]) == 0 && c.offset == offsets[n]);
    ++n;
  }
  CHECK(n == 5 && walker.error() == WalkError::None && walker.offset() == kStreamDwords);
  CHECK(!walker.next(&c));

  // On the video engine the PIPE_CONTROL is refused at offset 0.
  IntelSklCommandWalker video(ArrayView<const uint32_t>(kStream), packet::kVideo);
  CHECK(!video.next(&c) && video.error() == WalkError::WrongEngine && video.error_offset() == 0);

  // Every truncated prefix: whole commands are returned, a cut one is reported as truncated, nothing is read past the prefix.
  for (uint32_t len = 0; len < kStreamDwords; ++len) {
    uint32_t copy[kStreamDwords];
    memcpy(copy, kStream, sizeof(copy));
    IntelSklCommandWalker cut(ArrayView<const uint32_t>(copy, len), packet::kRender);
    uint32_t end = 0;
    while (cut.next(&c)) end = c.offset + c.dwords;
    CHECK(end <= len);
    const bool boundary = len == 0 || len == 6 || len == 11 || len == 16 || len == 17;
    CHECK(boundary ? cut.error() == WalkError::None : cut.error() == WalkError::Truncated);
  }
  // Every single-bit flip: the walker never runs past the stream and either ends cleanly or names the word it stopped at.
  for (uint32_t word = 0; word < kStreamDwords; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t copy[kStreamDwords];
      memcpy(copy, kStream, sizeof(copy));
      copy[word] ^= 1u << bit;
      IntelSklCommandWalker flipped(ArrayView<const uint32_t>(copy), packet::kRender);
      uint32_t end = 0, count = 0;
      while (flipped.next(&c)) {
        CHECK(c.offset == end && c.dwords >= 1 && c.offset + c.dwords <= kStreamDwords);
        end = c.offset + c.dwords;
        ++count;
      }
      CHECK(count <= kStreamDwords);
      if (flipped.error() == WalkError::None) CHECK(end == kStreamDwords);
      else CHECK(flipped.error_offset() == end && end < kStreamDwords);
    }
  }
}

// The commands of 7.4 in order, as the document lists them (DX9_CONSTANT_BUFFER_POOL_ALLOC has no encoding: left out).
const char* const kGoldenOrder[] = {
    "PIPE_CONTROL", "PIPELINE_SELECT",
    "3DSTATE_WM", "3DSTATE_PS", "3DSTATE_SF", "3DSTATE_SBE", "3DSTATE_SBE_SWIZ", "3DSTATE_VS", "3DSTATE_HS", "3DSTATE_GS",
    "3DSTATE_STREAMOUT", "3DSTATE_DS", "3DSTATE_CLIP", "3DSTATE_RASTER", "3DSTATE_TE", "3DSTATE_VF", "3DSTATE_WM_HZ_OP",
    "3DSTATE_URB_VS", "3DSTATE_URB_HS", "3DSTATE_URB_DS", "3DSTATE_URB_GS",
    "3DSTATE_BINDING_TABLE_POOL_ALLOC", "3DSTATE_GATHER_POOL_ALLOC",
    "3DSTATE_PUSH_CONSTANT_ALLOC_VS", "3DSTATE_PUSH_CONSTANT_ALLOC_HS", "3DSTATE_PUSH_CONSTANT_ALLOC_DS", "3DSTATE_PUSH_CONSTANT_ALLOC_GS",
    "3DSTATE_PUSH_CONSTANT_ALLOC_PS", "3DSTATE_CONSTANT_VS", "3DSTATE_CONSTANT_HS", "3DSTATE_CONSTANT_DS", "3DSTATE_CONSTANT_GS",
    "3DSTATE_CONSTANT_PS",
    "3DSTATE_VF_INSTANCING", "3DSTATE_VF_SGVS", "3DSTATE_VF_TOPOLOGY", "3DSTATE_SO_DECL_LIST", "3DSTATE_SO_BUFFER", "3DSTATE_SO_BUFFER",
    "3DSTATE_SO_BUFFER", "3DSTATE_SO_BUFFER",
    "STATE_BASE_ADDRESS", "STATE_SIP",
    "3DSTATE_DRAWING_RECTANGLE", "3DSTATE_DEPTH_BUFFER", "3DSTATE_CHROMA_KEY", "3DSTATE_CHROMA_KEY", "3DSTATE_CHROMA_KEY",
    "3DSTATE_CHROMA_KEY", "3DSTATE_LINE_STIPPLE", "3DSTATE_AA_LINE_PARAMETERS", "3DSTATE_STENCIL_BUFFER", "3DSTATE_HIER_DEPTH_BUFFER",
    "3DSTATE_CLEAR_PARAMS", "3DSTATE_MONOFILTER_SIZE", "3DSTATE_MULTISAMPLE", "3DSTATE_POLY_STIPPLE_OFFSET",
    "3DSTATE_POLY_STIPPLE_PATTERN", "3DSTATE_SAMPLER_PALETTE_LOAD0", "3DSTATE_SAMPLER_PALETTE_LOAD1", "3DSTATE_INDEX_BUFFER",
    "3DSTATE_VERTEX_BUFFERS", "3DSTATE_VERTEX_ELEMENTS", "3DSTATE_VF_COMPONENT_PACKING", "3DSTATE_VF_STATISTICS",
    "3DSTATE_CC_STATE_POINTERS", "3DSTATE_BLEND_STATE_POINTERS", "3DSTATE_PS_EXTRA", "3DSTATE_PS_BLEND",
    "3DSTATE_SAMPLER_STATE_POINTERS_VS", "3DSTATE_SAMPLER_STATE_POINTERS_HS", "3DSTATE_SAMPLER_STATE_POINTERS_DS",
    "3DSTATE_SAMPLER_STATE_POINTERS_GS", "3DSTATE_SAMPLER_STATE_POINTERS_PS", "3DSTATE_SCISSOR_STATE_POINTERS",
    "3DSTATE_VIEWPORT_STATE_POINTERS_CC", "3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP",
    "3DSTATE_BINDING_TABLE_POINTERS_VS", "3DSTATE_BINDING_TABLE_POINTERS_HS", "3DSTATE_BINDING_TABLE_POINTERS_DS",
    "3DSTATE_BINDING_TABLE_POINTERS_GS", "3DSTATE_BINDING_TABLE_POINTERS_PS",
    "3DPRIMITIVE", "MI_BATCH_BUFFER_END",
};
constexpr uint32_t kGoldenCount = sizeof(kGoldenOrder) / sizeof(kGoldenOrder[0]);

constexpr uint64_t kBatchGpu = 0x0012'3000ull;
constexpr uint32_t kBufferDwords = 2048;

const IntelMemCommands& gen9_commands() {
  static const IntelMemCommands commands(uint16_t{900});
  return commands;
}

// The command of the golden batch at index `n` of kGoldenOrder.
struct GoldenWalk {
  WalkedCommand commands[kGoldenCount];
  uint32_t count = 0;
};

GoldenWalk walk_golden(ArrayView<const uint32_t> batch) {
  GoldenWalk g;
  IntelSklCommandWalker walker(batch, packet::kRender);
  WalkedCommand c;
  while (g.count < kGoldenCount && walker.next(&c)) g.commands[g.count++] = c;
  CHECK(walker.error() == WalkError::None);
  CHECK(!walker.next(&c));
  return g;
}

void test_golden_batch(bool pooled) {
  static uint32_t buffer[kBufferDwords];
  for (uint32_t& d : buffer) d = 0xDEADBEEFu;
  GoldenBatchLayout layout;
  CHECK(build_golden_batch(gen9_commands(), ArrayView<uint32_t>(buffer), kBatchGpu, pooled, &layout) == MemStatus::Ok);
  CHECK(layout.batch_bytes % 4 == 0 && layout.batch_bytes > 0);
  CHECK(layout.state_offset % 64 == 0 && layout.state_offset >= layout.batch_bytes);
  CHECK(layout.cc_viewport_offset == layout.state_offset && layout.zero_state_offset == layout.state_offset + 64);
  CHECK(layout.total_bytes == layout.zero_state_offset + 128 && layout.total_bytes <= sizeof(buffer));

  const ArrayView<const uint32_t> all(buffer, kBufferDwords);
  const GoldenWalk g = walk_golden(all.first(layout.batch_bytes / 4));
  CHECK(g.count == kGoldenCount);
  for (uint32_t i = 0; i < g.count && i < kGoldenCount; ++i) {
    if (strcmp(g.commands[i].info->name, kGoldenOrder[i]) != 0) {
      printf("golden command %u is %s, expected %s\n", i, g.commands[i].info->name, kGoldenOrder[i]);
      CHECK(false);
    }
    // Fixed-length commands carry their documented length.
    if (g.commands[i].info->dwords != 0 && g.commands[i].info->length_bits != 0 && strcmp(g.commands[i].info->name, "MI_LOAD_REGISTER_IMM"))
      CHECK(g.commands[i].dwords == g.commands[i].info->dwords);
  }
  if (g.count != kGoldenCount) return;
  auto at = [&](uint32_t index, uint32_t dword) { return buffer[g.commands[index].offset + dword]; };

  // Step 1: PIPE_CONTROL with CS stall and every flush, then PIPELINE_SELECT 0x69040300.
  CHECK(at(0, 0) == 0x7A000004u && at(0, 1) == 0x00101021u);
  CHECK(at(1, 0) == 0x69040300u);
  // Step 2: zeroed stage packets.
  for (uint32_t i = 2; i <= 16; ++i)
    for (uint32_t d = 1; d < g.commands[i].dwords; ++d) CHECK(at(i, d) == 0);
  // Step 3: URB.
  CHECK(at(17, 0) == 0x78300000u && at(17, 1) == 0x08010040u);
  CHECK(at(18, 0) == 0x78310000u && at(18, 1) == 0x1E000000u);
  CHECK(at(19, 0) == 0x78320000u && at(19, 1) == 0x1E000000u);
  CHECK(at(20, 0) == 0x78330000u && at(20, 1) == 0x1E000000u);
  // Step 5: triangle list, SO declaration list of one zeroed entry (5 dwords, length field 3), SO buffers 0 to 3.
  CHECK(at(35, 0) == 0x784B0000u && at(35, 1) == 4);
  CHECK(at(36, 0) == 0x79170003u && g.commands[36].dwords == 5);
  for (uint32_t i = 0; i < 4; ++i) CHECK(at(37 + i, 0) == 0x79180006u && at(37 + i, 1) == (i << 29));
  // Step 6: STATE_BASE_ADDRESS (19 dwords): general, surface, dynamic, instruction at the batch; sizes one page; modify bits.
  CHECK(at(41, 0) == 0x61010011u);
  CHECK(at(41, 1) == (0x00123000u | 1) && at(41, 2) == 0);
  CHECK(at(41, 3) == 0);
  CHECK(at(41, 4) == (0x00123000u | 1) && at(41, 6) == (0x00123000u | 1) && at(41, 8) == 1 && at(41, 10) == (0x00123000u | 1));
  for (uint32_t d = 12; d <= 15; ++d) CHECK(at(41, d) == 0x00001001u);
  CHECK(at(41, 16) == 1 && at(41, 17) == 0 && at(41, 18) == 0);
  CHECK(at(42, 0) == 0x61020001u && at(42, 1) == 0 && at(42, 2) == 0);
  // Step 7: null depth buffer (type 7, D32_FLOAT), chroma keys 0 to 3, one-entry palette loads.
  CHECK(at(44, 0) == 0x78050006u && at(44, 1) == ((7u << 29) | (1u << 18)));
  for (uint32_t i = 0; i < 4; ++i) CHECK(at(45 + i, 0) == 0x79040002u && at(45 + i, 1) == (i << 30));
  CHECK(at(58, 0) == 0x79020000u && g.commands[58].dwords == 2);
  CHECK(at(59, 0) == 0x790C0000u && g.commands[59].dwords == 2);
  // Step 8: 33 vertex buffers (133 dwords), each null with address modify and its index; 34 elements (69 dwords).
  CHECK(at(61, 0) == 0x78080083u && g.commands[61].dwords == 133);
  for (uint32_t i = 0; i < 33; ++i) {
    CHECK(at(61, 1 + 4 * i) == ((i << 26) | 0x6000u));
    CHECK(at(61, 2 + 4 * i) == 0 && at(61, 3 + 4 * i) == 0 && at(61, 4 + 4 * i) == 0);
  }
  CHECK(at(62, 0) == 0x78090043u && g.commands[62].dwords == 69);
  for (uint32_t i = 0; i < 34; ++i) CHECK(at(62, 1 + 2 * i) == 0x02000000u && at(62, 2 + 2 * i) == 0x22230000u);
  CHECK(at(64, 0) == 0x680B0000u);
  // Step 9: pointers into the state area (offsets from the dynamic and surface state bases, which are the batch).
  const uint32_t zero = layout.zero_state_offset;
  CHECK(at(65, 1) == (zero | 1) && at(66, 1) == (zero | 1));
  for (uint32_t i = 69; i <= 74; ++i) CHECK(at(i, 1) == zero);   // five samplers, scissor
  CHECK(at(75, 1) == layout.cc_viewport_offset);
  CHECK(at(76, 1) == zero);
  for (uint32_t i = 77; i <= 81; ++i) CHECK(at(i, 1) == zero && zero < 0x10000u);
  // Step 10: 3DPRIMITIVE triangle list, one vertex, one instance; MI_BATCH_BUFFER_END last.
  CHECK(at(82, 0) == 0x7B000005u && at(82, 1) == 4 && at(82, 2) == 1 && at(82, 3) == 0 && at(82, 4) == 1);
  CHECK(at(83, 0) == 0x05000000u && g.commands[83].offset * 4 + 4 == layout.batch_bytes);

  // The state: CC viewport 0.0 to 1.0, everything else zero.
  CHECK(buffer[layout.cc_viewport_offset / 4] == 0 && buffer[layout.cc_viewport_offset / 4 + 1] == kOneFloat);
  for (uint32_t i = layout.cc_viewport_offset / 4 + 2; i < layout.total_bytes / 4; ++i) CHECK(buffer[i] == 0);
  // Everything between the end of the batch and the state is zero or the pool batch; nothing past total_bytes was touched by the
  // build except the clear.
  if (pooled) {
    CHECK(layout.pool_offset % 64 == 0 && layout.pool_offset >= layout.batch_bytes && layout.pool_bytes == 32);
    const uint32_t p = layout.pool_offset / 4;
    for (uint32_t i = layout.batch_bytes / 4; i < p; ++i) CHECK(buffer[i] == 0);   // MI_NOOP padding
    CHECK(buffer[p] == 0x70050004u && buffer[p + 1] == 0x80000000u && buffer[p + 2] == 0x00777000u);
    CHECK(buffer[p + 3] == 0 && buffer[p + 4] == 0 && buffer[p + 5] == 0 && buffer[p + 6] == 0x05000000u && buffer[p + 7] == 0);
    IntelSklCommandWalker pool(all.subview(p, layout.pool_bytes / 4), packet::kRender);
    WalkedCommand c;
    CHECK(pool.next(&c) && strcmp(c.info->name, "MEDIA_POOL_STATE") == 0 && c.dwords == 6);
    CHECK(pool.next(&c) && strcmp(c.info->name, "MI_BATCH_BUFFER_END") == 0);
    CHECK(pool.next(&c) && strcmp(c.info->name, "MI_NOOP") == 0 && !pool.next(&c) && pool.error() == WalkError::None);
    CHECK(layout.state_offset >= layout.pool_offset + layout.pool_bytes);
  } else {
    CHECK(layout.pool_offset == 0 && layout.pool_bytes == 0);
  }
  for (uint32_t i = layout.total_bytes / 4; i < kBufferDwords; ++i) CHECK(buffer[i] == 0);

  // The ring side: one MI_BATCH_BUFFER_START (privileged, GGTT) per batch.
  uint32_t ring[8] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  CHECK(emit_golden_start(gen9_commands(), w, kBatchGpu, layout) == MemStatus::Ok);
  CHECK(w.count() == (pooled ? 6u : 3u));
  CHECK((ring[0] & 0xFFFFFF00u) == 0x18800000u && (ring[0] & 0xFF) == 1 && (ring[0] & (1u << 8)) == 0);   // GGTT: bit 8 clear
  CHECK(ring[1] == 0x00123000u && ring[2] == 0);
  if (pooled) CHECK(ring[3] == ring[0] && ring[4] == 0x00123000u + layout.pool_offset && ring[5] == 0);
}

void test_golden_failures() {
  static uint32_t buffer[kBufferDwords];
  GoldenBatchLayout layout;
  CHECK(build_golden_batch(gen9_commands(), ArrayView<uint32_t>(buffer), kBatchGpu + 0x40, false, &layout) == MemStatus::BadArgument);
  CHECK(build_golden_batch(gen9_commands(), ArrayView<uint32_t>(buffer), kBatchGpu, false, nullptr) == MemStatus::BadArgument);
  const IntelMemCommands gen8(uint16_t{800});
  CHECK(build_golden_batch(gen8, ArrayView<uint32_t>(buffer), kBatchGpu, false, &layout) == MemStatus::BadArgument);
  // Find the size it needs, then every smaller buffer fails with NoSpace and writes nothing past its end.
  CHECK(build_golden_batch(gen9_commands(), ArrayView<uint32_t>(buffer), kBatchGpu, true, &layout) == MemStatus::Ok);
  const uint32_t need = layout.total_bytes / 4;
  for (uint32_t size = 0; size < need; ++size) {
    for (uint32_t& d : buffer) d = 0xA5A5A5A5u;
    GoldenBatchLayout small;
    CHECK(build_golden_batch(gen9_commands(), ArrayView<uint32_t>(buffer, size), kBatchGpu, true, &small) == MemStatus::NoSpace);
    for (uint32_t i = size; i < kBufferDwords; ++i) CHECK(buffer[i] == 0xA5A5A5A5u);
  }
  CHECK(build_golden_batch(gen9_commands(), ArrayView<uint32_t>(buffer, need), kBatchGpu, true, &layout) == MemStatus::Ok);
  // emit_golden_start: no room, an empty layout, an unaligned address.
  uint32_t ring[5] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  CHECK(emit_golden_start(gen9_commands(), w, kBatchGpu, layout) == MemStatus::NoSpace && w.count() == 0);
  IntelMemCommandWriter w2{ArrayView<uint32_t>(ring)};
  CHECK(emit_golden_start(gen9_commands(), w2, kBatchGpu, GoldenBatchLayout{}) == MemStatus::BadArgument);
  CHECK(emit_golden_start(gen9_commands(), w2, kBatchGpu + 4, layout) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_tables();
  test_fields();
  test_begin_packet();
  test_find();
  test_walker();
  test_golden_batch(false);
  test_golden_batch(true);
  test_golden_failures();
  if (g_failed) {
    printf("IntelSklPacketTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklPacketTest: all passed\n");
  return 0;
}
