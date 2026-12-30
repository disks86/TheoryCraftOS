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

// The background and end-of-tile programs (Agx.md 11.3): built for real tilebuffer layouts, decoded with the G5a decoder and run on a
// one-pixel model of the instructions they use (moves from uniforms, special registers, texel fetches answering per sample, waits,
// st_tile and imgwblk records). Checked: clears from the clear-colour uniforms into every sample, loads at the pixel for one and four
// samples (one pass per sample, 16-bit or 32-bit coordinates, the wait before the stores), spilled targets skipped, the end-of-tile
// stores through texture state register i with the tilebuffer offset in a register and f16 stored as i16, one imgwblk word by word
// against the bit table of Agx.Opcodes.md, the USC word blocks and Counts words, the program address flag, every refusal, and out of
// memory at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStateRecords.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStructures.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTileProgram.hpp"

using namespace hardware::agx;
namespace gpu = hardware::gpu;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

struct Machine {
  uint16_t h[256] = {};
  uint16_t u[512] = {};
  uint16_t sr[256] = {};
  uint32_t sr32[256] = {};
  struct Fetch {
    uint32_t ts, ss, dim, lod_type, mask;
    AgxOperand coord, lod;
    uint32_t x, y, sample;
  };
  struct Tile {
    uint32_t offset, format, mask, samples;
    uint32_t value[4];
    bool after_wait;
  };
  struct Block {
    uint32_t offset_bytes, ts, dim, format, explicit_coords;
    AgxOperand coord, uvs, heap;
    uint32_t coord_value;
  };
  std::vector<Fetch> fetches;
  std::vector<Tile> tiles;
  std::vector<Block> blocks;
  std::vector<AgxOp> trace;
  int outstanding = 0;   // fetches not yet waited for
  int stores_before_wait = 0;
  bool stopped = false, bad = false;
  uint32_t traps = 0;

  uint32_t r(uint32_t reg) const { return h[2 * reg] | static_cast<uint32_t>(h[2 * reg + 1]) << 16; }
  uint32_t rd(const AgxOperand& o) const {
    if (o.kind == AgxValueKind::Imm) return o.value;
    const uint16_t* bank = o.kind == AgxValueKind::Uniform ? u : h;
    if (o.kind != AgxValueKind::Reg && o.kind != AgxValueKind::Uniform) return 0;
    return o.size == 16 ? bank[o.value] : bank[o.value] | static_cast<uint32_t>(bank[o.value + 1]) << 16;
  }
  void wr(const AgxOperand& o, uint32_t v) {
    if (o.kind != AgxValueKind::Reg) {
      bad = true;
      return;
    }
    h[o.value] = static_cast<uint16_t>(v);
    if (o.size == 32) h[o.value + 1] = static_cast<uint16_t>(v >> 16);
  }
};

// The texel the model's fetch returns: distinct per target, component and sample.
uint32_t texel(uint32_t ts, uint32_t c, uint32_t sample) { return 0x1000u * (ts + 1) + 0x10u * c + sample; }

bool run(Machine& m, ConstByteView code) {
  uint32_t pc = 0;
  while (pc < code.size()) {
    AgxDecoded d;
    if (!agx_decode(code.subview(pc), d)) return false;
    const AgxOpcodeInfo& info = agx_opcode(d.op);
    AgxOperand ops[8];
    uint32_t n = 0;
    for (uint32_t f = 0; f < info.field_count; ++f) {
      const AgxInstructionField& field = kAgxInstructionFields[info.field_first + f];
      if (field.role != AgxFieldRole::Dest && field.role != AgxFieldRole::Src) continue;
      if (!agx_decode_operand(static_cast<AgxOperandEncoding>(field.detail), d.raw[f], ops[n])) return false;
      ++n;
    }
    auto fv = [&](AgxField which) {
      uint32_t v = 0;
      (void)agx_decoded_field(d, which, v);
      return v;
    };
    pc += d.length;
    m.trace.push_back(d.op);
    if (m.stopped) {
      if (d.op != AgxOp::Trap) return false;
      ++m.traps;
      continue;
    }
    switch (d.op) {
      case AgxOp::Stop: m.stopped = true; break;
      case AgxOp::Ldimm32: case AgxOp::Ldimm16: m.wr(ops[0], fv(AgxField::Imm)); break;
      case AgxOp::Mov: m.wr(ops[0], m.rd(ops[1])); break;
      case AgxOp::Mfsr:
        // 32-bit reads see the whole special register; the model keeps them below 2^16 except for the layer.
        m.wr(ops[0], ops[0].size == 32 ? m.sr32[fv(AgxField::Sr)] : m.sr[fv(AgxField::Sr)]);
        break;
      case AgxOp::Or: m.wr(ops[0], m.rd(ops[1]) | m.rd(ops[2])); break;
      case AgxOp::Shl: m.wr(ops[0], m.rd(ops[1]) << (m.rd(ops[2]) & 31)); break;
      case AgxOp::Shr: m.wr(ops[0], m.rd(ops[1]) >> (m.rd(ops[2]) & 31)); break;
      case AgxOp::Smpi: {
        Machine::Fetch f{ops[2].value, ops[3].value, fv(AgxField::Dim), fv(AgxField::LodType), fv(AgxField::Mask), ops[4], ops[5], 0, 0, 0};
        if (ops[4].size == 16) {
          f.x = m.h[ops[4].value];
          f.y = m.h[ops[4].value + 1];
        } else {
          f.x = m.r(ops[4].value / 2);
          f.y = m.r(ops[4].value / 2 + 1);
          f.sample = m.r(ops[4].value / 2 + 2);
        }
        m.fetches.push_back(f);
        uint32_t k = 0;
        for (uint32_t c = 0; c < 4; ++c) {
          if (!((f.mask >> c) & 1)) continue;
          const uint32_t v = texel(f.ts, c, f.sample);
          m.h[ops[0].value + 2 * k] = static_cast<uint16_t>(v);
          m.h[ops[0].value + 2 * k + 1] = static_cast<uint16_t>(v >> 16);
          ++k;
        }
        ++m.outstanding;
        break;
      }
      case AgxOp::Wait: m.outstanding = 0; break;
      case AgxOp::StTile: {
        Machine::Tile t{fv(AgxField::Offset), fv(AgxField::Format), fv(AgxField::Mask), m.rd(ops[2]), {}, m.outstanding == 0};
        for (uint32_t k = 0; k < 4; ++k) t.value[k] = m.r(ops[0].value / 2 + k);
        if (ops[1].kind != AgxValueKind::Imm || ops[1].value != 0) m.bad = true;
        m.tiles.push_back(t);
        break;
      }
      case AgxOp::Imgwblk: {
        Machine::Block b{m.rd(ops[0]), ops[2].value, fv(AgxField::Dim), fv(AgxField::Format), fv(AgxField::ExplicitCoords), ops[3], ops[4], ops[1],
                         m.rd(ops[3])};
        if (ops[0].kind != AgxValueKind::Reg || ops[2].kind != AgxValueKind::Ts) m.bad = true;
        m.blocks.push_back(b);
        break;
      }
      case AgxOp::Pixwait:
      default:
        printf("  model: unexpected %s\n", info.mnemonic);
        return false;
    }
  }
  return m.stopped && m.traps == 8 && !m.bad;
}

AgxTilebufferLayout layout_of(std::initializer_list<const char*> names, uint32_t samples) {
  const AgxFormatInfo* formats[kAgxMaxRenderTargets] = {};
  uint32_t n = 0;
  for (const char* name : names) formats[n++] = name ? agx_format(name) : nullptr;
  AgxTilebufferLayout layout;
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(formats, n), samples, &layout) == Status::Ok);
  return layout;
}

AgxTileTarget target_of(const char* name) {
  const AgxFormatInfo* f = agx_format(name);
  AgxTileTarget t;
  t.render_format = f->render_format;
  t.components = f->api_components;
  return t;
}

// --------------------------------------------------------------------------------------------------------------------------- tests

void test_clear() {
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", "R16G16_FLOAT", nullptr, "R32_UINT"}, 1);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[0] = key.op[1] = key.op[3] = AgxBackgroundOp::Clear;
  key.targets[0] = target_of("R8G8B8A8_UNORM");
  key.targets[1] = target_of("R16G16_FLOAT");
  key.targets[3] = target_of("R32_UINT");
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
  CHECK(info.uniform_halves == kAgxClearUniformBase + 8 * 4 && info.texture_states == 0 && !info.uses_sampler && !info.end_of_tile);
  CHECK(info.general_halves == 2 * 20 && info.general_halves % 8 == 0);   // r4..r19: targets 0 to 3
  Machine m;
  for (uint32_t i = 0; i < 4; ++i) {
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t v = 0xA0000000u | i << 8 | c;
      m.u[kAgxClearUniformBase + 8 * i + 2 * c] = static_cast<uint16_t>(v);
      m.u[kAgxClearUniformBase + 8 * i + 2 * c + 1] = static_cast<uint16_t>(v >> 16);
    }
  }
  CHECK(run(m, code.view()));
  CHECK(m.tiles.size() == 3 && m.fetches.empty());
  const uint32_t targets[3] = {0, 1, 3}, masks[3] = {0xF, 0x3, 0x1};
  for (uint32_t k = 0; k < 3 && k < m.tiles.size(); ++k) {
    const Machine::Tile& t = m.tiles[k];
    const uint32_t i = targets[k];
    CHECK(t.offset == tib.offset[i] && t.format == key.targets[i].render_format && t.mask == masks[k] && t.samples == 0xFF);
    for (uint32_t c = 0; c < 4; ++c) {
      if ((masks[k] >> c) & 1) CHECK(t.value[c] == (0xA0000000u | i << 8 | c));
    }
  }
  // The register-level reading of the first clear: mov r4, u4 (32-bit).
  AgxDecoded d;
  CHECK(agx_decode(code.view(), d) && d.op == AgxOp::Mov);
  // A 4x MSAA clear stores every sample at once.
  const AgxTilebufferLayout tib4 = layout_of({"R8G8B8A8_UNORM"}, 4);
  AgxBackgroundKey key4;
  key4.layout = &tib4;
  key4.op[0] = AgxBackgroundOp::Clear;
  key4.targets[0] = target_of("R8G8B8A8_UNORM");
  CHECK(agx_background_program(key4, code, &info, &message) == ShaderError::None);
  Machine m4;
  CHECK(run(m4, code.view()) && m4.tiles.size() == 1 && m4.tiles[0].samples == 0xFF);
  // Nothing to do: still a program (stop and traps).
  AgxBackgroundKey none;
  none.layout = &tib;
  CHECK(agx_background_program(none, code, &info, &message) == ShaderError::None);
  Machine m0;
  CHECK(run(m0, code.view()) && m0.tiles.empty() && info.general_halves == 8 && info.uniform_halves == 0);
}

void test_load() {
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", "R32G32_FLOAT", "R8_UNORM"}, 1);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[0] = AgxBackgroundOp::Load;
  key.op[1] = AgxBackgroundOp::Clear;
  key.op[2] = AgxBackgroundOp::Load;
  key.targets[0] = target_of("R8G8B8A8_UNORM");
  key.targets[1] = target_of("R32G32_FLOAT");
  key.targets[2] = target_of("R8_UNORM");
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
  CHECK(info.uses_sampler && info.texture_states == 3 && info.uniform_halves == kAgxClearUniformBase + 16);
  Machine m;
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 37;
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 1029;
  CHECK(run(m, code.view()));
  CHECK(m.fetches.size() == 2 && m.tiles.size() == 3);
  for (const Machine::Fetch& f : m.fetches) {
    CHECK(f.ss == 0 && f.dim == static_cast<uint32_t>(AgxDim::V2d) && f.lod_type == static_cast<uint32_t>(AgxLodType::AutoLod));
    CHECK(f.coord.kind == AgxValueKind::Reg && f.coord.size == 16 && f.x == 37 && f.y == 1029);
    CHECK(f.lod.kind == AgxValueKind::Imm && f.lod.value == 0);
  }
  if (m.fetches.size() == 2) CHECK(m.fetches[0].ts == 0 && m.fetches[0].mask == 0xF && m.fetches[1].ts == 2 && m.fetches[1].mask == 0x1);
  // Clear first (target 1), then the loads after the wait.
  if (m.tiles.size() == 3) {
    CHECK(m.tiles[0].offset == tib.offset[1] && m.tiles[0].mask == 0x3);
    CHECK(m.tiles[1].offset == tib.offset[0] && m.tiles[1].after_wait && m.tiles[1].samples == 0xFF);
    for (uint32_t c = 0; c < 4; ++c) CHECK(m.tiles[1].value[c] == texel(0, c, 0));
    CHECK(m.tiles[2].offset == tib.offset[2] && m.tiles[2].mask == 0x1 && m.tiles[2].value[0] == texel(2, 0, 0) && m.tiles[2].after_wait);
  }
}

void test_load_msaa() {
  const AgxTilebufferLayout tib = layout_of({"R16G16B16A16_FLOAT", "R8G8_UNORM"}, 4);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[0] = key.op[1] = AgxBackgroundOp::Load;
  key.targets[0] = target_of("R16G16B16A16_FLOAT");
  key.targets[1] = target_of("R8G8_UNORM");
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
  Machine m;
  m.h[2] = m.h[3] = m.h[4] = m.h[5] = 0xDEAD;   // the high halves must be cleared before the 16-bit reads
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 5;
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 9;
  CHECK(run(m, code.view()));
  CHECK(m.fetches.size() == 8 && m.tiles.size() == 8);
  for (uint32_t k = 0; k < m.fetches.size(); ++k) {
    const Machine::Fetch& f = m.fetches[k];
    CHECK(f.dim == static_cast<uint32_t>(AgxDim::V2dMs) && f.coord.size == 32 && f.x == 5 && f.y == 9 && f.sample == k / 2 && f.ts == k % 2);
  }
  for (uint32_t k = 0; k < m.tiles.size(); ++k) {
    const Machine::Tile& t = m.tiles[k];
    const uint32_t s = k / 2, i = k % 2;
    CHECK(t.samples == (1u << s) && t.after_wait && t.offset == tib.offset[i] && t.value[0] == texel(i, 0, s) && t.value[1] == texel(i, 1, s));
  }
  // Two samples: two passes.
  const AgxTilebufferLayout tib2 = layout_of({"R8G8B8A8_UNORM"}, 2);
  AgxBackgroundKey key2;
  key2.layout = &tib2;
  key2.op[0] = AgxBackgroundOp::Load;
  key2.targets[0] = target_of("R8G8B8A8_UNORM");
  CHECK(agx_background_program(key2, code, &info, &message) == ShaderError::None);
  Machine m2;
  CHECK(run(m2, code.view()) && m2.tiles.size() == 2 && m2.tiles[0].samples == 1 && m2.tiles[1].samples == 2);
}

void test_spilled() {
  // Eight RGBA32F targets: 4..7 spill. Loads of spilled targets are skipped, clears refused, stores skipped.
  const char* f = "R32G32B32A32_FLOAT";
  const AgxTilebufferLayout tib = layout_of({f, f, f, f, f, f, f, f}, 1);
  CHECK(tib.spilled[5] && !tib.spilled[0]);
  AgxBackgroundKey key;
  key.layout = &tib;
  for (uint32_t i = 0; i < 8; ++i) {
    key.op[i] = AgxBackgroundOp::Load;
    key.targets[i] = target_of(f);
  }
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
  Machine m;
  CHECK(run(m, code.view()) && m.fetches.size() == 4 && m.tiles.size() == 4 && info.texture_states == 4);
  key.op[6] = AgxBackgroundOp::Clear;   // a cleared spilled target: written through the heap (AgxSpilledTargetTest runs it)
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None && info.uses_spilled_heap);
  AgxEndOfTileKey eot;
  eot.layout = &tib;
  for (uint32_t i = 0; i < 8; ++i) {
    eot.store[i] = true;
    eot.targets[i] = target_of(f);
  }
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::None);
  Machine e;
  CHECK(run(e, code.view()) && e.blocks.size() == 4 && info.texture_states == 4 && info.end_of_tile);
}

void test_end_of_tile() {
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", "R16G16B16A16_FLOAT", "R10G10B10A2_UNORM", nullptr, "R32_SINT"}, 1);
  AgxEndOfTileKey key;
  key.layout = &tib;
  const char* names[5] = {"R8G8B8A8_UNORM", "R16G16B16A16_FLOAT", "R10G10B10A2_UNORM", nullptr, "R32_SINT"};
  for (uint32_t i = 0; i < 5; ++i) {
    if (!names[i]) continue;
    key.store[i] = true;
    key.targets[i] = target_of(names[i]);
  }
  key.store[2] = false;   // not stored (a discarded attachment)
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_end_of_tile_program(key, code, &info, &message) == ShaderError::None);
  CHECK(info.end_of_tile && info.texture_states == 5 && !info.uses_sampler && info.uniform_halves == 0 && info.general_halves == 8);
  Machine m;
  CHECK(run(m, code.view()));
  CHECK(m.blocks.size() == 3);
  const uint32_t targets[3] = {0, 1, 4};
  const uint32_t formats[3] = {static_cast<uint32_t>(AgxRenderFormat::kU8norm), static_cast<uint32_t>(AgxRenderFormat::kI16),   // f16 as i16
                               static_cast<uint32_t>(AgxRenderFormat::kI32)};
  for (uint32_t k = 0; k < 3 && k < m.blocks.size(); ++k) {
    const Machine::Block& b = m.blocks[k];
    CHECK(b.ts == targets[k] && b.offset_bytes == tib.offset[targets[k]] && b.format == formats[k] && b.dim == static_cast<uint32_t>(AgxDim::V2d));
    CHECK(b.explicit_coords == 0 && b.uvs.kind == AgxValueKind::Imm && b.uvs.value == 0 && b.heap.kind == AgxValueKind::None);
    CHECK(b.coord.kind == AgxValueKind::Reg && b.coord.value == 0 && b.coord.size == 32);
  }
  // MSAA stores use the multisampled dimension.
  const AgxTilebufferLayout tib4 = layout_of({"R8G8B8A8_UNORM"}, 4);
  AgxEndOfTileKey key4;
  key4.layout = &tib4;
  key4.store[0] = true;
  key4.targets[0] = target_of("R8G8B8A8_UNORM");
  CHECK(agx_end_of_tile_program(key4, code, &info, &message) == ShaderError::None);
  Machine m4;
  CHECK(run(m4, code.view()) && m4.blocks.size() == 1 && m4.blocks[0].dim == static_cast<uint32_t>(AgxDim::V2dMs));

  // The words of the first store: ldimm32 r1, 0 then imgwblk with the bits of Agx.Opcodes.md: 0xb1, length bit 15, format bit 0 at
  // bit 8 and bits 3..1 at 64..66, the offset register (half 2) at 9..14, the coordinate 0, uvs immediate 0 (case bit at 31), texture
  // state 0 at 32..37 (case 00 at 38..39), dim 2 at 40..42, the fixed bits 43, 46 and 67.
  CHECK(agx_end_of_tile_program(key4, code, &info, &message) == ShaderError::None);
  AgxDecoded first;
  CHECK(agx_decode(code.view(), first) && first.op == AgxOp::Ldimm32);
  AgxDecoded store;
  CHECK(agx_decode(code.view().subview(first.length), store) && store.op == AgxOp::Imgwblk && store.length == 10);
  const uint8_t expected[10] = {0xb1, 0x84, 0x00, 0x80, 0x00, 0x48 | 0x04, 0x00, 0x00, 0x0a, 0x00};   // dim 4 (2d_ms): 0x400 in word 1
  CHECK(memcmp(code.view().subview(first.length).data(), expected, 10) == 0);
  // Single-sample: dim 2 gives 0x4a in byte 5.
  AgxEndOfTileKey key1 = key4;
  const AgxTilebufferLayout tib1 = layout_of({"R8G8B8A8_UNORM"}, 1);
  key1.layout = &tib1;
  CHECK(agx_end_of_tile_program(key1, code, &info, &message) == ShaderError::None);
  const uint8_t expected1[10] = {0xb1, 0x84, 0x00, 0x80, 0x00, 0x4a, 0x00, 0x00, 0x0a, 0x00};
  CHECK(code.size() > first.length + 10u && memcmp(code.view().subview(first.length).data(), expected1, 10) == 0);
}

// Layered passes: the layer from threadgroup_in_grid_z (a value above 16 bits, so only its low half may reach the coordinate).
void test_layered() {
  constexpr uint32_t kLayer = 0x50007;   // layer 7 with garbage above bit 15
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  for (uint32_t samples : {1u, 4u}) {
    const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", "R32_FLOAT"}, samples);
    AgxBackgroundKey key;
    key.layout = &tib;
    key.layered = true;
    key.op[0] = AgxBackgroundOp::Load;
    key.op[1] = AgxBackgroundOp::Clear;
    key.targets[0] = target_of("R8G8B8A8_UNORM");
    key.targets[1] = target_of("R32_FLOAT");
    CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
    Machine m;
    m.h[2] = m.h[3] = m.h[4] = m.h[5] = m.h[6] = m.h[7] = 0xDEAD;
    m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 21;
    m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 40;
    m.sr32[static_cast<uint32_t>(AgxSr::ThreadgroupInGridZ)] = kLayer;
    CHECK(run(m, code.view()));
    CHECK(m.fetches.size() == samples && m.tiles.size() == 1 + samples);
    for (uint32_t k = 0; k < m.fetches.size(); ++k) {
      const Machine::Fetch& f = m.fetches[k];
      CHECK(f.coord.size == 32 && f.x == 21 && f.y == 40 && f.ts == 0);
      if (samples == 1) CHECK(f.dim == static_cast<uint32_t>(AgxDim::V2dArray) && f.sample == 7);
      else CHECK(f.dim == static_cast<uint32_t>(AgxDim::V2dMsArray) && f.sample == (7u << 16 | k));
    }
    CHECK(info.general_halves % 8 == 0 && info.general_halves >= (samples == 1 ? 2 * 8 : 2 * 37));

    AgxEndOfTileKey eot;
    eot.layout = &tib;
    eot.layered = true;
    eot.store[0] = eot.store[1] = true;
    eot.targets[0] = key.targets[0];
    eot.targets[1] = key.targets[1];
    CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::None);
    Machine e;
    e.sr32[static_cast<uint32_t>(AgxSr::ThreadgroupInGridZ)] = kLayer;
    CHECK(run(e, code.view()) && e.blocks.size() == 2);
    for (const Machine::Block& b : e.blocks) {
      CHECK(b.explicit_coords == 0 && b.coord.kind == AgxValueKind::Reg && b.coord.size == 32 && b.coord.value != 0);
      if (samples == 1) CHECK(b.dim == static_cast<uint32_t>(AgxDim::V2dArray) && b.coord_value == 7);
      else CHECK(b.dim == static_cast<uint32_t>(AgxDim::V2dMsArray) && b.coord_value == 7u << 16);
    }
    if (e.blocks.size() == 2) CHECK(e.blocks[0].offset_bytes == tib.offset[0] && e.blocks[1].offset_bytes == tib.offset[1]);
  }
  // A layered pass with nothing to store or load reads no layer.
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM"}, 1);
  AgxEndOfTileKey eot;
  eot.layout = &tib;
  eot.layered = true;
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::None && info.general_halves == 8);
}

// Partial programs: every present target loaded and stored, whatever the main programs do; spilled targets stay in memory.
void test_partial() {
  const char* f = "R32G32B32A32_FLOAT";
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", nullptr, f, f, f, f}, 1);
  // The four RGBA32F targets fill the 64 bytes of a sample, so the RGBA8 target 0 spills.
  CHECK(tib.spilled[0] && !tib.spilled[2] && !tib.spilled[5] && !tib.present[1]);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[0] = AgxBackgroundOp::Clear;   // a cleared spilled target: the main program writes it to memory, the partial one leaves it
  key.targets[0] = target_of("R8G8B8A8_UNORM");
  for (uint32_t i = 2; i < 6; ++i) key.targets[i] = target_of(f);
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_partial_background_program(key, code, &info, &message) == ShaderError::None);
  CHECK(info.uses_sampler && info.uniform_halves == 0 && !info.end_of_tile && info.texture_states == 6);
  Machine m;
  CHECK(run(m, code.view()) && m.fetches.size() == 4 && m.tiles.size() == 4);
  const uint32_t loaded[4] = {2, 3, 4, 5};
  for (uint32_t k = 0; k < 4 && k < m.fetches.size(); ++k) CHECK(m.fetches[k].ts == loaded[k] && m.tiles[k].offset == tib.offset[loaded[k]]);
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None && info.uses_spilled_heap && info.uniform_halves == 12);

  AgxEndOfTileKey eot;
  eot.layout = &tib;
  eot.targets[0] = key.targets[0];
  for (uint32_t i = 2; i < 6; ++i) eot.targets[i] = target_of(f);
  eot.store[3] = true;   // the main program stores one target only
  CHECK(agx_partial_end_of_tile_program(eot, code, &info, &message) == ShaderError::None && info.end_of_tile && info.texture_states == 6);
  Machine e;
  CHECK(run(e, code.view()) && e.blocks.size() == 4);
  for (uint32_t k = 0; k < 4 && k < e.blocks.size(); ++k) CHECK(e.blocks[k].ts == loaded[k]);
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::None && info.texture_states == 4);
  Machine one;
  CHECK(run(one, code.view()) && one.blocks.size() == 1);
  // The partial programs check the targets as the main ones do: a present target without a valid description is refused.
  key.targets[3].components = 0;
  CHECK(agx_partial_background_program(key, code, &info, &message) == ShaderError::BadArgument);
  eot.targets[2].render_format = 200;
  CHECK(agx_partial_end_of_tile_program(eot, code, &info, &message) == ShaderError::BadArgument);
}

void test_refusals() {
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  AgxBackgroundKey bg;
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);   // no layout
  AgxEndOfTileKey eot;
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::BadArgument);
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", nullptr}, 1);
  bg.layout = &tib;
  eot.layout = &tib;
  bg.op[0] = AgxBackgroundOp::Clear;
  bg.targets[0] = target_of("R8G8B8A8_UNORM");
  eot.store[0] = true;
  eot.targets[0] = target_of("R8G8B8A8_UNORM");
  CHECK(agx_partial_background_program(AgxBackgroundKey{}, code, &info, &message) == ShaderError::BadArgument);
  CHECK(agx_partial_end_of_tile_program(AgxEndOfTileKey{}, code, &info, &message) == ShaderError::BadArgument);
  // A target the layout does not have.
  bg.op[1] = AgxBackgroundOp::Load;
  bg.targets[1] = target_of("R8G8B8A8_UNORM");
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  bg.op[1] = AgxBackgroundOp::None;
  eot.store[5] = true;
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::BadArgument);
  eot.store[5] = false;
  // An unknown operation, bad component counts, an unknown render format.
  bg.op[0] = static_cast<AgxBackgroundOp>(7);
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  bg.op[0] = AgxBackgroundOp::Clear;
  bg.targets[0].components = 0;
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  bg.targets[0].components = 5;
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  bg.targets[0] = target_of("R8G8B8A8_UNORM");
  bg.targets[0].render_format = 9;
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  eot.targets[0].render_format = kAgxNoRenderFormat;
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::BadArgument);
  eot.targets[0] = target_of("R8G8B8A8_UNORM");
  // A broken layout: a sample count of 3, an offset past st_tile's field.
  AgxTilebufferLayout bad = tib;
  bad.samples = 3;
  bg.targets[0] = target_of("R8G8B8A8_UNORM");
  bg.layout = &bad;
  eot.layout = &bad;
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::BadArgument);
  bad.samples = 1;
  bad.offset[0] = 0x200;
  CHECK(agx_background_program(bg, code, &info, &message) == ShaderError::BadArgument);
  CHECK(*message != 0);
}

void test_usc() {
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", "R16G16_FLOAT"}, 2);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[0] = AgxBackgroundOp::Load;
  key.op[1] = AgxBackgroundOp::Clear;
  key.targets[0] = target_of("R8G8B8A8_UNORM");
  key.targets[1] = target_of("R16G16_FLOAT");
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message;
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
  AgxTileProgramResources res;
  res.code = 0x12340;
  res.uniforms = 0x1'0000'1000;
  res.textures = 0x1'0000'2000;
  res.sampler = 0x1'0000'3000;
  uint8_t block[128] = {};
  uint32_t bytes = 0, rsrc = 0;
  CHECK(agx_tile_program_usc(info, tib, res, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Ok);
  std::vector<AgxUscRecord> kinds;
  bool shader_ok = false, registers_ok = false, shared_ok = false, uniform_ok = false;
  uint32_t walked = 0;
  CHECK(agx_walk_usc(ConstByteView(block, bytes), [&](const AgxUscEntry& e, ConstByteView record) {
          kinds.push_back(e.kind);
          if (e.kind == AgxUscRecord::Shader) {
            cs::USCShader s;
            shader_ok = cs::unpack(record, &s) && s.unk_2 == 3 && s.code == res.code && !s.loads_varyings;
          } else if (e.kind == AgxUscRecord::Registers) {
            cs::USCRegisters r;
            registers_ok = cs::unpack(record, &r) && r.register_count == info.general_halves && r.spill_size == 0 && r.unk_1 == 0 && r.unk_4 == 0;
          } else if (e.kind == AgxUscRecord::Shared) {
            shared_ok = record.size() == 4 && memcmp(record.data(), &block[e.offset], 4) == 0;
            cs::USCShared s;
            shared_ok = shared_ok && cs::unpack(record, &s) && s.layout == tib.shared.layout && s.bytes_per_threadgroup == tib.shared.bytes_per_threadgroup;
          } else if (e.kind == AgxUscRecord::Uniform) {
            cs::USCUniform u;
            uniform_ok = cs::unpack(record, &u) && u.start_halfs == kAgxClearUniformBase && u.size_halfs == 16 && u.buffer == res.uniforms;
          }
          return true;
        }, &walked) == Status::Ok);
  CHECK(walked == bytes && shader_ok && registers_ok && shared_ok && uniform_ok);
  const AgxUscRecord order[] = {AgxUscRecord::Uniform, AgxUscRecord::Texture, AgxUscRecord::Sampler, AgxUscRecord::Shared,
                                AgxUscRecord::Shader, AgxUscRecord::Registers, AgxUscRecord::NoPreshader};
  CHECK(kinds.size() == 7);
  for (uint32_t k = 0; k < kinds.size() && k < 7; ++k) CHECK(kinds[k] == order[k]);
  cs::Counts counts;
  uint8_t word[4] = {static_cast<uint8_t>(rsrc), static_cast<uint8_t>(rsrc >> 8), static_cast<uint8_t>(rsrc >> 16), static_cast<uint8_t>(rsrc >> 24)};
  CHECK(cs::unpack(ConstByteView(word, 4), &counts));
  CHECK(counts.uniform_register_count == 64 && counts.texture_state_register_count == 8 && counts.sampler_state_register_count == cs::SamplerStates::k4Compact);
  CHECK(counts.preshader_register_count == 16);   // the smallest group: no preshader registers are used

  // End of tile: textures, shared, shader, registers, no preshader; Counts without samplers.
  AgxEndOfTileKey eot;
  eot.layout = &tib;
  eot.store[0] = eot.store[1] = true;
  eot.targets[0] = key.targets[0];
  eot.targets[1] = key.targets[1];
  CHECK(agx_end_of_tile_program(eot, code, &info, &message) == ShaderError::None);
  AgxTileProgramResources only_textures;
  only_textures.code = 0x40;
  only_textures.textures = 0x2000;
  CHECK(agx_tile_program_usc(info, tib, only_textures, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Ok);
  kinds.clear();
  CHECK(agx_walk_usc(ConstByteView(block, bytes), [&](const AgxUscEntry& e, ConstByteView) { kinds.push_back(e.kind); return true; }, &walked) == Status::Ok);
  CHECK(kinds.size() == 5 && kinds[0] == AgxUscRecord::Texture && kinds[1] == AgxUscRecord::Shared && kinds[4] == AgxUscRecord::NoPreshader);
  word[0] = static_cast<uint8_t>(rsrc);
  word[1] = static_cast<uint8_t>(rsrc >> 8);
  word[2] = static_cast<uint8_t>(rsrc >> 16);
  word[3] = static_cast<uint8_t>(rsrc >> 24);
  CHECK(cs::unpack(ConstByteView(word, 4), &counts) && counts.sampler_state_register_count == cs::SamplerStates::k0);

  // Refusals: a missing address, no code, a block that does not fit, misaligned textures.
  AgxTileProgramResources missing = only_textures;
  missing.textures = 0;
  CHECK(agx_tile_program_usc(info, tib, missing, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid && bytes == 0);
  missing = only_textures;
  missing.code = 0;
  CHECK(agx_tile_program_usc(info, tib, missing, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid);
  missing = only_textures;
  missing.textures = 0x2004;
  CHECK(agx_tile_program_usc(info, tib, missing, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid);
  CHECK(agx_tile_program_usc(info, tib, only_textures, ByteView(block, 12), &bytes, &rsrc) != Status::Ok && bytes == 0);
  AgxTileProgramInfo bg_info;
  CHECK(agx_background_program(key, code, &bg_info, &message) == ShaderError::None);
  AgxTileProgramResources no_sampler = res;
  no_sampler.sampler = 0;
  CHECK(agx_tile_program_usc(bg_info, tib, no_sampler, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid);
  AgxTileProgramResources no_uniforms = res;
  no_uniforms.uniforms = 0;
  CHECK(agx_tile_program_usc(bg_info, tib, no_uniforms, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid);
  bg_info.uniform_halves = 3;
  CHECK(agx_tile_program_usc(bg_info, tib, res, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid);

  // The render command's address field.
  uint32_t address = 0;
  CHECK(agx_tile_program_address(0x4000, &address) && address == 0x4004);
  CHECK(!agx_tile_program_address(0x4020, &address) && address == 0);
  CHECK(!agx_tile_program_address(0x1'0000'0000ull, &address));
}

void test_out_of_memory() {
  const AgxTilebufferLayout tib = layout_of({"R8G8B8A8_UNORM", "R16G16_FLOAT"}, 4);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[0] = AgxBackgroundOp::Load;
  key.op[1] = AgxBackgroundOp::Clear;
  key.targets[0] = target_of("R8G8B8A8_UNORM");
  key.targets[1] = target_of("R16G16_FLOAT");
  AgxEndOfTileKey eot;
  eot.layout = &tib;
  eot.store[0] = eot.store[1] = true;
  eot.targets[0] = key.targets[0];
  eot.targets[1] = key.targets[1];
  for (uint32_t n = 0; n < 64; ++n) {
    ByteBuffer code(g_arena);
    AgxTileProgramInfo info;
    const char* message;
    g_arena.fail_after(n);
    const ShaderError a = agx_background_program(key, code, &info, &message);
    g_arena.clear_failures();
    CHECK(a == ShaderError::None || a == ShaderError::OutOfMemory);
    if (a == ShaderError::None) {
      Machine m;
      CHECK(run(m, code.view()) && m.tiles.size() == 5);
    }
    ByteBuffer code2(g_arena);
    g_arena.fail_after(n);
    const ShaderError b = agx_end_of_tile_program(eot, code2, &info, &message);
    g_arena.clear_failures();
    CHECK(b == ShaderError::None || b == ShaderError::OutOfMemory);
  }
}

}  // namespace

int main() {
  test_clear();
  test_load();
  test_load_msaa();
  test_spilled();
  test_end_of_tile();
  test_layered();
  test_partial();
  test_refusals();
  test_usc();
  test_out_of_memory();
  if (g_failed) {
    printf("AgxTileProgramTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxTileProgramTest: all passed\n");
  return 0;
}
