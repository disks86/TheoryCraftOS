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

// Background and end-of-tile programs (Agx.md 11.3) over the G5a encoder.
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTileProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSpilledTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStateRecords.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStructures.hpp"

namespace hardware::agx {
namespace {

using gpu::ShaderError;

constexpr uint32_t kColorBase = 4;          // r(4 + 4i): target i's colour, as in the fragment convention
constexpr uint32_t kCoordHalf = 2;          // r1: the pixel coordinates (two halves, or 32-bit x in r1, y in r2, sample in r3)
constexpr uint32_t kMaxTileOffset = 0x200;  // st_tile's immediate offset is 9 bits
constexpr uint32_t kLayerReg = 36;          // the layer << 16 of a multisampled layered background program (above every colour register)

AgxOperand r32(uint32_t reg) { return AgxOperand::reg(reg * 2, 32); }

// The render formats of Agx.Formats.md (the `format` enumeration of Agx.Opcodes.md without its rtz variants).
bool render_format_known(uint8_t f) { return f <= 8 || f == 10 || f == 12 || f == 13; }

uint32_t round_halves(uint32_t highest_register) { return (2 * (highest_register + 1) + 7) & ~7u; }

ShaderError fail(const char** message, ShaderError error, const char* text) {
  *message = text;
  return error;
}

// The checks both programs make on a target they touch.
ShaderError check_target(const AgxTilebufferLayout& tib, uint32_t i, const AgxTileTarget& t, const char** message) {
  if (i >= tib.target_count || !tib.present[i]) [[unlikely]] return fail(message, ShaderError::BadArgument, "a render target the tilebuffer layout does not have");
  if (t.components == 0 || t.components > 4 || !render_format_known(t.render_format)) [[unlikely]]
    return fail(message, ShaderError::BadArgument, "a render target without a render format or with a bad component count");
  if (!tib.spilled[i] && tib.offset[i] >= kMaxTileOffset) [[unlikely]] return fail(message, ShaderError::BadArgument, "a tilebuffer offset past the instruction's field");
  return ShaderError::None;
}

ShaderError finish(AgxProgramWriter& w, const char** message) {
  (void)w.end();
  if (!w.ok()) [[unlikely]] {
    return w.out_of_memory() ? fail(message, ShaderError::OutOfMemory, "out of memory")
                             : fail(message, ShaderError::BadArgument, "a tile program instruction that does not encode");
  }
  return ShaderError::None;
}

// st_tile of target i's colour from r(4 + 4i) into the samples in `samples`.
void store_tile(AgxProgramWriter& w, const AgxTilebufferLayout& tib, uint32_t i, const AgxTileTarget& t, uint32_t samples) {
  const uint32_t mask = (1u << t.components) - 1;
  AgxOperand value = r32(kColorBase + 4 * i);
  value.mask = static_cast<uint8_t>(mask);
  const AgxOperand ops[] = {value, AgxOperand::imm(0), AgxOperand::imm(samples)};
  const AgxFieldValue fields[] = {{AgxField::Offset, tib.offset[i]}, {AgxField::Format, t.render_format}, {AgxField::Mask, mask}};
  (void)w.emit(AgxOp::StTile, ops, fields);
}

}  // namespace

ShaderError agx_background_program(const AgxBackgroundKey& key, ByteBuffer& code, AgxTileProgramInfo* info, const char** message) {
  *message = "";
  *info = AgxTileProgramInfo{};
  if (!key.layout) [[unlikely]] return fail(message, ShaderError::BadArgument, "the background program needs the tilebuffer layout");
  const AgxTilebufferLayout& tib = *key.layout;
  if (tib.samples != 1 && tib.samples != 2 && tib.samples != 4) [[unlikely]] return fail(message, ShaderError::BadArgument, "a sample count other than 1, 2 or 4");

  uint32_t clears = 0, loads = 0, spilled_clears = 0;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    const AgxBackgroundOp op = key.op[i];
    if (op == AgxBackgroundOp::None) continue;
    if (op != AgxBackgroundOp::Clear && op != AgxBackgroundOp::Load) [[unlikely]] return fail(message, ShaderError::BadArgument, "an unknown background operation");
    const ShaderError e = check_target(tib, i, key.targets[i], message);
    if (e != ShaderError::None) [[unlikely]] return e;
    if (tib.spilled[i]) {
      // A spilled target lives in memory: there is nothing to load, but a clear must reach the image.
      if (op == AgxBackgroundOp::Clear) spilled_clears |= 1u << i;
      continue;
    }
    if (op == AgxBackgroundOp::Clear) clears |= 1u << i;
    else loads |= 1u << i;
  }

  code.clear();
  AgxProgramWriter w(code);
  uint32_t highest = 0;
  // Clears first: the colour from the uniforms into r(4 + 4i), then every sample of the pixel.
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    if (!((clears >> i) & 1)) continue;
    const AgxTileTarget& t = key.targets[i];
    const uint32_t base = kColorBase + 4 * i;
    for (uint32_t c = 0; c < t.components; ++c) {
      const AgxOperand ops[] = {r32(base + c), AgxOperand::uniform(kAgxClearUniformBase + kAgxClearUniformStride * i + 2 * c, 32)};
      (void)w.emit(AgxOp::Mov, ops);
    }
    store_tile(w, tib, i, t, 0xFF);
    highest = base + 3 > highest ? base + 3 : highest;
    info->uniform_halves = kAgxClearUniformBase + kAgxClearUniformStride * (i + 1);
  }
  if (spilled_clears) {
    // Spilled targets: the colour from the uniforms, then every sample of each pixel inside the image through the heap (no coverage:
    // the background program fills every sample).
    AgxSpillEmitter spill(w, tib.samples);
    spill.begin();
    for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
      if (!((spilled_clears >> i) & 1)) continue;
      const uint32_t base = kColorBase + 4 * i;
      for (uint32_t c = 0; c < key.targets[i].components; ++c) {
        const AgxOperand ops[] = {r32(base + c), AgxOperand::uniform(kAgxClearUniformBase + kAgxClearUniformStride * i + 2 * c, 32)};
        (void)w.emit(AgxOp::Mov, ops);
      }
      spill.begin_target(i);
      for (uint32_t s = 0; s < tib.samples; ++s) spill.store(i, s, base);
      spill.end_target();
      const uint32_t halves = kAgxClearUniformBase + kAgxClearUniformStride * (i + 1);
      info->uniform_halves = halves > info->uniform_halves ? halves : info->uniform_halves;
    }
    highest = kAgxSpillLastRegister;
    info->uses_spilled_heap = true;
  }
  if (loads) {
    // The pixel's coordinates: 16-bit x and y for an unlayered single-sampled pass; else 32-bit x in r1, y in r2 (zero-extended by
    // clearing the registers before the 16-bit reads) and in r3 the sample index (2D MS), the layer (2D array: the layer is the
    // threadgroup's z position in the grid of tiles and layers) or both, sample in the low and layer in the high half (2D MS array).
    // The layer is in range (one threadgroup per layer the pass renders), so it is not clamped.
    const bool msaa = tib.samples > 1;
    const bool wide = msaa || key.layered;
    const AgxSr sr[2] = {AgxSr::ThreadInGridX, AgxSr::ThreadInGridY};
    for (uint32_t k = 0; k < 2; ++k) {
      if (wide) {
        const AgxOperand zero[] = {r32(1 + k)};
        const AgxFieldValue imm[] = {{AgxField::Imm, 0}};
        (void)w.emit(AgxOp::Ldimm32, zero, imm);
      }
      const AgxOperand ops[] = {AgxOperand::reg(wide ? 2 * (1 + k) : kCoordHalf + k, 16)};
      const AgxFieldValue f[] = {{AgxField::Sr, static_cast<uint32_t>(sr[k])}};
      (void)w.emit(AgxOp::Mfsr, ops, f);
    }
    if (key.layered) {
      // r3 = layer (array) or layer << 16 (MS array, the sample index ORed into the low half per pass below); r4 keeps the layer
      // term for the MS passes.
      const uint32_t layer_reg = msaa ? kLayerReg : 3;
      const AgxOperand ops[] = {r32(layer_reg)};
      const AgxFieldValue f[] = {{AgxField::Sr, static_cast<uint32_t>(AgxSr::ThreadgroupInGridZ)}};
      (void)w.emit(AgxOp::Mfsr, ops, f);
      const AgxOperand trim[] = {r32(layer_reg), r32(layer_reg), AgxOperand::imm(16)};
      (void)w.emit(AgxOp::Shl, trim);   // the low 16 bits of the layer, in the high half
      if (!msaa) {
        const AgxOperand down[] = {r32(3), r32(3), AgxOperand::imm(16)};
        (void)w.emit(AgxOp::Shr, down);
      }
    }
    const AgxOperand coord = wide ? r32(1) : AgxOperand::reg(kCoordHalf, 16);
    const uint32_t coord_top = msaa && key.layered ? kLayerReg : 3;
    highest = wide ? (highest > coord_top ? highest : coord_top) : (highest > 1 ? highest : 1);
    const AgxDim dim = msaa ? (key.layered ? AgxDim::V2dMsArray : AgxDim::V2dMs) : (key.layered ? AgxDim::V2dArray : AgxDim::V2d);
    // One pass per sample: fetch every loaded target (at most 8 outstanding in the wait group, Agx.md 11.9), wait, store.
    for (uint32_t s = 0; s < tib.samples; ++s) {
      if (msaa) {
        const AgxOperand ops[] = {r32(3)};
        const AgxFieldValue imm[] = {{AgxField::Imm, s}};
        (void)w.emit(AgxOp::Ldimm32, ops, imm);
        if (key.layered) {
          const AgxOperand merge[] = {r32(3), r32(3), r32(kLayerReg)};
          (void)w.emit(AgxOp::Or, merge);
        }
      }
      for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
        if (!((loads >> i) & 1)) continue;
        const uint32_t mask = (1u << key.targets[i].components) - 1;
        AgxOperand dest = r32(kColorBase + 4 * i);
        dest.mask = static_cast<uint8_t>(mask);
        const AgxOperand ops[] = {dest, AgxOperand::none(), AgxOperand::of(AgxValueKind::Ts, i), AgxOperand::of(AgxValueKind::Ss, 0), coord,
                                  AgxOperand::imm(0), AgxOperand::none()};
        const AgxFieldValue fields[] = {{AgxField::Dim, static_cast<uint32_t>(dim)},
                                        {AgxField::Mask, mask},
                                        {AgxField::LodType, static_cast<uint32_t>(AgxLodType::AutoLod)}};
        (void)w.emit(AgxOp::Smpi, ops, fields);
        const uint32_t top = kColorBase + 4 * i + 3;
        highest = top > highest ? top : highest;
      }
      const AgxFieldValue group[] = {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}};
      (void)w.emit(AgxOp::Wait, ArrayView<const AgxOperand>(), group);
      for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
        if ((loads >> i) & 1) store_tile(w, tib, i, key.targets[i], msaa ? 1u << s : 0xFFu);
      }
    }
    info->uses_sampler = true;
    info->texture_states = 32 - static_cast<uint32_t>(__builtin_clz(loads));
  }
  const ShaderError e = finish(w, message);
  if (e != ShaderError::None) [[unlikely]] return e;
  info->general_halves = round_halves(highest);
  return ShaderError::None;
}

ShaderError agx_end_of_tile_program(const AgxEndOfTileKey& key, ByteBuffer& code, AgxTileProgramInfo* info, const char** message) {
  *message = "";
  *info = AgxTileProgramInfo{};
  info->end_of_tile = true;
  if (!key.layout) [[unlikely]] return fail(message, ShaderError::BadArgument, "the end-of-tile program needs the tilebuffer layout");
  const AgxTilebufferLayout& tib = *key.layout;
  if (tib.samples != 1 && tib.samples != 2 && tib.samples != 4) [[unlikely]] return fail(message, ShaderError::BadArgument, "a sample count other than 1, 2 or 4");
  uint32_t stores = 0;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    if (!key.store[i]) continue;
    const ShaderError e = check_target(tib, i, key.targets[i], message);
    if (e != ShaderError::None) [[unlikely]] return e;
    if (!tib.spilled[i]) stores |= 1u << i;
  }

  code.clear();
  AgxProgramWriter w(code);
  uint32_t highest = 0, k = 0;
  const bool msaa = tib.samples > 1;
  const uint32_t dim = static_cast<uint32_t>(msaa ? (key.layered ? AgxDim::V2dMsArray : AgxDim::V2dMs)
                                                  : (key.layered ? AgxDim::V2dArray : AgxDim::V2d));
  // With implicit coordinates the coordinate operand of a layered store carries the layer (the threadgroup's z position in the grid of
  // tiles and layers) in its low half, or in its high half with 0 in the low half for a multisampled one (Mesa's convention). Unlayered
  // stores take r0, which the operand ignores.
  uint32_t coord = 0;
  if (stores != 0 && key.layered) {
    coord = 1;
    k = 1;
    const AgxOperand ops[] = {r32(1)};
    const AgxFieldValue f[] = {{AgxField::Sr, static_cast<uint32_t>(AgxSr::ThreadgroupInGridZ)}};
    (void)w.emit(AgxOp::Mfsr, ops, f);
    const AgxOperand high[] = {r32(1), r32(1), AgxOperand::imm(16)};
    (void)w.emit(AgxOp::Shl, high);
    if (!msaa) {
      const AgxOperand low[] = {r32(1), r32(1), AgxOperand::imm(16)};
      (void)w.emit(AgxOp::Shr, low);
    }
    highest = 1;
  }
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    if (!((stores >> i) & 1)) continue;
    // The tilebuffer byte offset goes in a 32-bit register; each store has its own so none waits for the previous one's read.
    const uint32_t reg = 1 + k++;
    const AgxOperand offset[] = {r32(reg)};
    const AgxFieldValue imm[] = {{AgxField::Imm, tib.offset[i]}};
    (void)w.emit(AgxOp::Ldimm32, offset, imm);
    const uint8_t rf = key.targets[i].render_format;
    const uint32_t format = rf == static_cast<uint8_t>(AgxRenderFormat::kF16) ? static_cast<uint32_t>(AgxRenderFormat::kI16) : rf;
    const AgxOperand ops[] = {r32(reg), AgxOperand::none(), AgxOperand::of(AgxValueKind::Ts, i), r32(coord), AgxOperand::imm(0)};
    const AgxFieldValue fields[] = {{AgxField::ExplicitCoords, 0}, {AgxField::Dim, dim}, {AgxField::Format, format}};
    (void)w.emit(AgxOp::Imgwblk, ops, fields);
    highest = reg;
    info->texture_states = i + 1;
  }
  const ShaderError e = finish(w, message);
  if (e != ShaderError::None) [[unlikely]] return e;
  info->general_halves = round_halves(highest);
  return ShaderError::None;
}

ShaderError agx_partial_background_program(const AgxBackgroundKey& key, ByteBuffer& code, AgxTileProgramInfo* info, const char** message) {
  *message = "";
  *info = AgxTileProgramInfo{};
  if (!key.layout) [[unlikely]] return fail(message, ShaderError::BadArgument, "the background program needs the tilebuffer layout");
  AgxBackgroundKey partial = key;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i)
    partial.op[i] = i < key.layout->target_count && key.layout->present[i] ? AgxBackgroundOp::Load : AgxBackgroundOp::None;
  return agx_background_program(partial, code, info, message);
}

ShaderError agx_partial_end_of_tile_program(const AgxEndOfTileKey& key, ByteBuffer& code, AgxTileProgramInfo* info, const char** message) {
  *message = "";
  *info = AgxTileProgramInfo{};
  info->end_of_tile = true;
  if (!key.layout) [[unlikely]] return fail(message, ShaderError::BadArgument, "the end-of-tile program needs the tilebuffer layout");
  AgxEndOfTileKey partial = key;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) partial.store[i] = i < key.layout->target_count && key.layout->present[i];
  return agx_end_of_tile_program(partial, code, info, message);
}

Status agx_tile_program_usc(const AgxTileProgramInfo& info, const AgxTilebufferLayout& layout, const AgxTileProgramResources& resources,
                            ByteView out, uint32_t* bytes, uint32_t* rsrc_spec) {
  *bytes = 0;
  *rsrc_spec = 0;
  if (resources.code == 0 || info.general_halves > 256 || info.uniform_halves > 512 || info.texture_states > 127 ||
      (info.uniform_halves != 0 && info.uniform_halves <= kAgxClearUniformBase)) [[unlikely]]
    return Status::Invalid;
  AgxUscBuilder b(out);
  if (info.uses_spilled_heap) {
    if (resources.spilled_heap == 0 || info.uniform_halves <= kAgxClearUniformBase) [[unlikely]] return Status::Invalid;
    const Status s = b.uniform(kAgxSpillHeapUniform, 4, resources.spilled_heap);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  // The clear colours: halves kAgxClearUniformBase.. from the buffer, in records of at most 64 halves.
  for (uint32_t first = kAgxClearUniformBase; first < info.uniform_halves; first += 64) {
    const uint32_t left = info.uniform_halves - first;
    const uint32_t n = left > 64 ? 64 : left;
    if (resources.uniforms == 0) [[unlikely]] return Status::Invalid;
    const Status s = b.uniform(first, n, resources.uniforms + 2ull * (first - kAgxClearUniformBase));
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (info.texture_states != 0) {
    if (resources.textures == 0) [[unlikely]] return Status::Invalid;
    const Status s = b.texture(0, info.texture_states, resources.textures);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (info.uses_sampler) {
    if (resources.sampler == 0) [[unlikely]] return Status::Invalid;
    const Status s = b.sampler(0, 1, resources.sampler);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  // Both programs carry the tilebuffer's Shared record (11.2, 11.3 step 5); neither may spill.
  Status s = b.shared(layout.shared);
  if (s == Status::Ok) s = b.shader(AgxUscKind::BackgroundOrEndOfTile, resources.code, false);
  if (s == Status::Ok) s = b.registers(AgxUscKind::BackgroundOrEndOfTile, info.general_halves, 0, false);
  if (s == Status::Ok) s = b.finish(0, bytes);
  if (s != Status::Ok) [[unlikely]] {
    *bytes = 0;
    return s;
  }

  cs::Counts counts;
  counts.uniform_register_count = info.uniform_halves;
  counts.texture_state_register_count = info.texture_states;
  counts.sampler_state_register_count = info.uses_sampler ? cs::SamplerStates::k4Compact : cs::SamplerStates::k0;
  counts.preshader_register_count = 0;
  uint8_t word[cs::Counts::kBytes] = {};
  if (!cs::pack(counts, ByteView(word, sizeof(word)))) [[unlikely]] {
    *bytes = 0;
    return Status::Invalid;
  }
  *rsrc_spec = word[0] | static_cast<uint32_t>(word[1]) << 8 | static_cast<uint32_t>(word[2]) << 16 | static_cast<uint32_t>(word[3]) << 24;
  return Status::Ok;
}

bool agx_tile_program_address(uint64_t usc_block, uint32_t* out) {
  *out = 0;
  if ((usc_block & 63) != 0 || usc_block > 0xFFFFFFFFull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(usc_block) | kAgxTileProgramFlag;
  return true;
}

}  // namespace hardware::agx
