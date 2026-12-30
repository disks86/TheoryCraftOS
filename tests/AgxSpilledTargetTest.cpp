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

// Spilled render targets (Agx.md 11.3, 11.4, 11.9): the heap's descriptor pair (decoded field by field, the multisampled buffer image
// with its software words, every refusal), and the fragment epilog and background program writing and reading spilled targets, run on
// a one-thread model of the instructions (registers in halves, uniforms, the nesting counter r0l, device loads from a model of the heap,
// imgw and bindless smpi recorded or answered, the float and integer ALU the epilog uses). The sample index a multisampled write
// computes is checked against the image layout (agx_element_offset) for pixels across tile edges; pixels outside the image and
// uncovered samples are never written.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSpilledTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStateRecords.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTileProgram.hpp"

using namespace hardware::agx;
namespace gpu = hardware::gpu;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

constexpr uint64_t kHeapAddress = 0x12'3456'7000ull;
constexpr uint64_t kImageAddress = 0x40'0000'0000ull;

uint32_t fbits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float bitsf(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
bool near(float a, float b) { return fabsf(a - b) <= 1e-5f * (1.0f + fabsf(b)); }

// ------------------------------------------------------------------------------------------------------------- the instruction model

struct Machine {
  uint16_t h[256] = {};
  uint16_t u[512] = {};
  uint16_t sr[256] = {};
  uint8_t heap[kAgxSpillEntryBytes * kAgxMaxRenderTargets] = {};
  // What a bindless fetch returns: per sample, four 32-bit values.
  uint32_t image[4][4] = {};
  struct Write {
    uint32_t handle, x, y, dim, coherency;
    uint32_t value[4];
  };
  std::vector<Write> writes;
  struct Read {
    uint32_t handle, ss, dim, mask, x, y, sample;
  };
  std::vector<Read> reads;
  struct Tile {
    uint32_t offset, mask, samples;
    uint32_t value[4];
  };
  std::vector<Tile> tiles;
  std::vector<uint32_t> pixwaits;
  int outstanding = 0;   // loads and fetches not yet waited for
  bool stopped = false, bad = false;
  uint32_t traps = 0;

  uint32_t r(uint32_t reg) const { return h[2 * reg] | static_cast<uint32_t>(h[2 * reg + 1]) << 16; }
  void set(uint32_t reg, uint32_t v) {
    h[2 * reg] = static_cast<uint16_t>(v);
    h[2 * reg + 1] = static_cast<uint16_t>(v >> 16);
  }
  void setf(uint32_t reg, float f) { set(reg, fbits(f)); }
  void uniform32(uint32_t half, uint32_t v) {
    u[half] = static_cast<uint16_t>(v);
    u[half + 1] = static_cast<uint16_t>(v >> 16);
  }
  void set_heap_uniform() {
    uniform32(0, static_cast<uint32_t>(kHeapAddress));
    uniform32(2, static_cast<uint32_t>(kHeapAddress >> 32));
  }
  uint64_t rd(const AgxOperand& o) const {
    if (o.kind == AgxValueKind::Imm) return o.value;
    if (o.kind != AgxValueKind::Reg && o.kind != AgxValueKind::Uniform) return 0;
    const uint16_t* bank = o.kind == AgxValueKind::Uniform ? u : h;
    uint64_t v = 0;
    for (uint32_t k = 0; k < o.size / 16u; ++k) v |= static_cast<uint64_t>(bank[o.value + k]) << (16 * k);
    return v;
  }
  float fl(const AgxOperand& o) const {
    uint32_t b = static_cast<uint32_t>(rd(o));
    if (o.abs) b &= 0x7FFFFFFFu;
    if (o.neg) b ^= 0x80000000u;
    return bitsf(b);
  }
  void wr(const AgxOperand& o, uint64_t v) {
    if (o.kind != AgxValueKind::Reg) {
      bad = true;
      return;
    }
    for (uint32_t k = 0; k < o.size / 16u; ++k) h[o.value + k] = static_cast<uint16_t>(v >> (16 * k));
  }
  void wrf(const AgxOperand& o, float f, bool sat) {
    if (sat) f = f != f ? 0.0f : f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    wr(o, fbits(f));
  }
};

bool fcond(uint32_t cond, float a, float b) {
  bool v;
  switch (cond & 7) {
    case 0: v = a == b; break;
    case 1: v = a < b; break;
    case 2: v = a > b; break;
    default: v = false; break;
  }
  return (cond & 8) ? !v : v;
}
bool icond(uint32_t cond, uint32_t a, uint32_t b) {
  bool v;
  switch (cond & 7) {
    case 0: case 4: v = a == b; break;
    case 1: v = a < b; break;
    case 2: v = a > b; break;
    case 5: v = static_cast<int32_t>(a) < static_cast<int32_t>(b); break;
    case 6: v = static_cast<int32_t>(a) > static_cast<int32_t>(b); break;
    default: v = false; break;
  }
  return (cond & 8) ? !v : v;
}

uint32_t interleave(uint32_t x, uint32_t y) {
  uint32_t v = 0;
  for (uint32_t b = 0; b < 16; ++b) v |= ((x >> b) & 1u) << (2 * b) | ((y >> b) & 1u) << (2 * b + 1);
  return v;
}

bool run(Machine& m, ConstByteView code) {
  uint32_t pc = 0;
  for (uint32_t steps = 0; pc < code.size() && steps < 200000; ++steps) {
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
    if (m.stopped) {
      if (d.op != AgxOp::Trap) return false;
      ++m.traps;
      continue;
    }
    const uint16_t r0l = m.h[0];
    switch (d.op) {
      case AgxOp::IfIcmp: {
        const uint32_t nest = fv(AgxField::Nest);
        if (r0l != 0) m.h[0] = static_cast<uint16_t>(r0l + nest);
        else if (!icond(fv(AgxField::Cond), static_cast<uint32_t>(m.rd(ops[0])), static_cast<uint32_t>(m.rd(ops[1])))) m.h[0] = static_cast<uint16_t>(nest);
        continue;
      }
      case AgxOp::PopExec: {
        const uint32_t nest = fv(AgxField::Nest);
        m.h[0] = static_cast<uint16_t>(r0l > nest ? r0l - nest : 0);
        continue;
      }
      case AgxOp::Stop:
        m.stopped = true;
        continue;
      case AgxOp::Trap:
        return false;
      default:
        break;
    }
    if (r0l != 0) {
      if (d.op == AgxOp::Ldimm16 && ops[0].value == 0) m.h[0] = static_cast<uint16_t>(fv(AgxField::Imm));
      continue;
    }
    const bool sat = fv(AgxField::Saturate) != 0;
    switch (d.op) {
      case AgxOp::Ldimm16: case AgxOp::Ldimm32: m.wr(ops[0], fv(AgxField::Imm)); break;
      case AgxOp::Mov: m.wr(ops[0], m.rd(ops[1])); break;
      case AgxOp::And: m.wr(ops[0], m.rd(ops[1]) & m.rd(ops[2])); break;
      case AgxOp::Or: m.wr(ops[0], m.rd(ops[1]) | m.rd(ops[2])); break;
      case AgxOp::Xor: m.wr(ops[0], m.rd(ops[1]) ^ m.rd(ops[2])); break;
      case AgxOp::Shl: m.wr(ops[0], static_cast<uint32_t>(m.rd(ops[1])) << (m.rd(ops[2]) & 31)); break;
      case AgxOp::Shr: m.wr(ops[0], static_cast<uint32_t>(m.rd(ops[1])) >> (m.rd(ops[2]) & 31)); break;
      case AgxOp::Iadd: m.wr(ops[0], m.rd(ops[1]) + m.rd(ops[2])); break;
      case AgxOp::Isub: m.wr(ops[0], m.rd(ops[1]) - m.rd(ops[2])); break;
      case AgxOp::Imul: m.wr(ops[0], static_cast<uint32_t>(m.rd(ops[1])) * static_cast<uint32_t>(m.rd(ops[2]))); break;
      case AgxOp::Intl:
        if (ops[1].size != 16 || ops[2].size != 16) m.bad = true;
        m.wr(ops[0], interleave(static_cast<uint32_t>(m.rd(ops[1])), static_cast<uint32_t>(m.rd(ops[2]))));
        break;
      case AgxOp::Icsel:
        m.wr(ops[0], icond(fv(AgxField::Condition), static_cast<uint32_t>(m.rd(ops[1])), static_cast<uint32_t>(m.rd(ops[2]))) ? m.rd(ops[3]) : m.rd(ops[4]));
        break;
      case AgxOp::Fcsel: m.wr(ops[0], fcond(fv(AgxField::Condition), m.fl(ops[1]), m.fl(ops[2])) ? m.rd(ops[3]) : m.rd(ops[4])); break;
      case AgxOp::Fadd: m.wrf(ops[0], m.fl(ops[1]) + m.fl(ops[2]), sat); break;
      case AgxOp::Fmul: m.wrf(ops[0], m.fl(ops[1]) * m.fl(ops[2]), sat); break;
      case AgxOp::Mfsr: m.wr(ops[0], m.sr[fv(AgxField::Sr)]); break;
      case AgxOp::Load: {
        // A device load of 32-bit words from the heap at a 64-bit register address, immediate index 0.
        const uint64_t address = m.rd(ops[1]);
        const uint32_t mask = fv(AgxField::Mask);
        if (ops[1].size != 64 || ops[2].kind != AgxValueKind::Imm || ops[2].value != 0 || fv(AgxField::Format) != static_cast<uint32_t>(AgxFormat::I32) ||
            address < kHeapAddress || address - kHeapAddress + 4u * static_cast<uint32_t>(__builtin_popcount(mask)) > sizeof(m.heap)) {
          m.bad = true;
          break;
        }
        uint32_t k = 0;
        for (uint32_t c = 0; c < 4; ++c) {
          if (!((mask >> c) & 1)) continue;
          uint32_t word;
          memcpy(&word, &m.heap[address - kHeapAddress + 4 * c], 4);
          m.set(ops[0].value / 2 + k++, word);
        }
        ++m.outstanding;
        break;
      }
      case AgxOp::Wait: m.outstanding = 0; break;
      case AgxOp::Smpi: {
        // Bindless: the heap in u0 (64-bit), the byte offset in a 32-bit register; 32-bit x, y (and sample) coordinates.
        if (ops[1].kind != AgxValueKind::Uniform || ops[1].value != 0 || ops[1].size != 64 || ops[2].kind != AgxValueKind::Reg ||
            ops[2].size != 32 || ops[4].size != 32 || ops[3].kind != AgxValueKind::Ss) {
          m.bad = true;
          break;
        }
        Machine::Read rd{static_cast<uint32_t>(m.rd(ops[2])), ops[3].value, fv(AgxField::Dim), fv(AgxField::Mask), m.r(ops[4].value / 2),
                         m.r(ops[4].value / 2 + 1), 0};
        if (rd.dim == static_cast<uint32_t>(AgxDim::V2dMs)) rd.sample = m.r(ops[4].value / 2 + 2);
        if (rd.sample > 3) {
          m.bad = true;
          break;
        }
        uint32_t k = 0;
        for (uint32_t c = 0; c < 4; ++c)
          if ((rd.mask >> c) & 1) m.set(ops[0].value / 2 + k++, m.image[rd.sample][c]);
        m.reads.push_back(rd);
        ++m.outstanding;
        break;
      }
      case AgxOp::Imgw: {
        if (ops[0].kind != AgxValueKind::Reg || ops[0].size != 32 || ops[0].count != 4 || ops[1].kind != AgxValueKind::Uniform || ops[1].value != 0 ||
            ops[2].size != 32 || ops[3].size != 32 || ops[4].kind != AgxValueKind::Imm || ops[4].value != 0 || m.outstanding != 0) {
          m.bad = true;
          break;
        }
        Machine::Write w{static_cast<uint32_t>(m.rd(ops[2])), m.r(ops[3].value / 2), m.r(ops[3].value / 2 + 1), fv(AgxField::Dim),
                         fv(AgxField::Coherency), {}};
        for (uint32_t k = 0; k < 4; ++k) w.value[k] = m.r(ops[0].value / 2 + k);
        m.writes.push_back(w);
        break;
      }
      case AgxOp::StTile: {
        Machine::Tile t{fv(AgxField::Offset), fv(AgxField::Mask), static_cast<uint32_t>(m.rd(ops[2])), {}};
        for (uint32_t k = 0; k < 4; ++k) t.value[k] = m.r(ops[0].value / 2 + k);
        m.tiles.push_back(t);
        break;
      }
      case AgxOp::Pixwait: m.pixwaits.push_back(fv(AgxField::I)); break;
      case AgxOp::SampleMask: case AgxOp::ZsEmit: break;
      default:
        printf("  model: no %s\n", info.mnemonic);
        return false;
    }
  }
  return m.stopped && m.traps == 8 && !m.bad && m.h[0] == 0;
}

// ------------------------------------------------------------------------------------------------------------------------- helpers

struct Image {
  AgxImageDesc desc;
  AgxImagePlan plan;
  AgxView view;
};

Image image_of(const char* format, uint32_t width, uint32_t height, uint32_t samples, AgxLayout layout = AgxLayout::GpuTiled) {
  Image im;
  im.desc.channels = agx_format(format)->channels;
  im.desc.width = width;
  im.desc.height = height;
  im.desc.samples = samples;
  im.desc.layout = layout;
  im.desc.renderable = true;
  CHECK(agx_plan_image(im.desc, &im.plan) == Status::Ok);
  im.view.format = agx_format(format);
  im.view.dimension = samples > 1 ? cs::TextureDimension::k2DMultisampled : cs::TextureDimension::k2D;
  return im;
}

// Puts target i's descriptor pair into the model's heap.
void bind(Machine& m, uint32_t target, const Image& im) {
  CHECK(agx_spilled_target_descriptors(im.desc, im.plan, kImageAddress, im.view, ByteView(m.heap + agx_spill_texture_offset(target), kAgxSpillEntryBytes)) ==
        Status::Ok);
}

AgxTilebufferLayout spilled_layout(uint32_t targets, uint32_t spilled_mask, uint32_t samples) {
  AgxTilebufferLayout tib;
  tib.target_count = targets;
  tib.samples = samples;
  uint32_t offset = 0;
  for (uint32_t i = 0; i < targets; ++i) {
    tib.present[i] = true;
    tib.spilled[i] = ((spilled_mask >> i) & 1) != 0;
    tib.bytes[i] = 4;
    if (!tib.spilled[i]) {
      tib.offset[i] = offset;
      offset += 4;
    }
  }
  tib.sample_size = offset < 8 ? 8 : offset;
  // The Shared record of a real layout of the same sample count (only the USC block reads it).
  const AgxFormatInfo* rgba8[1] = {agx_format("R8G8B8A8_UNORM")};
  AgxTilebufferLayout real;
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(rgba8, 1), samples, &real) == Status::Ok);
  tib.shared = real.shared;
  return tib;
}

gpu::ShaderMetadata fragment_metadata(uint32_t colours, bool sample_mask) {
  gpu::ShaderMetadata md;
  md.stage = gpu::ShaderBackendStage::Fragment;
  md.target[kAgxTargetColorRegisters] = colours;
  md.target[kAgxTargetWritesSampleMask] = sample_mask;
  return md;
}

AgxEpilogTarget unorm_target() { return {true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Unorm, {}}; }

void colours(Machine& m, uint32_t target, float a, float b, float c, float d) {
  const uint32_t base = kAgxColorRegisterBase + 4 * target;
  m.setf(base, a), m.setf(base + 1, b), m.setf(base + 2, c), m.setf(base + 3, d);
}

// --------------------------------------------------------------------------------------------------------------------------- tests

void test_descriptors() {
  // One sample: the texture and the ordinary PBE of the image.
  const Image one = image_of("R8G8B8A8_UNORM", 100, 70, 1);
  uint8_t entry[kAgxSpillEntryBytes] = {};
  CHECK(agx_spilled_target_descriptors(one.desc, one.plan, kImageAddress, one.view, ByteView(entry, sizeof(entry))) == Status::Ok);
  cs::Texture t;
  cs::PBE p;
  CHECK(cs::unpack(ConstByteView(entry, 24), &t) && t.width == 100 && t.height == 70 && t.address == kImageAddress &&
        t.dimension == cs::TextureDimension::k2D);
  CHECK(cs::unpack(ConstByteView(entry + 24, 24), &p) && p.width == 100 && p.height == 70 && p.buffer == kImageAddress &&
        p.dimension == cs::TextureDimension::k2D && p.layout == cs::Layout::kGpu);
  uint8_t pbe[24] = {};
  CHECK(agx_pbe_descriptor(one.desc, one.plan, kImageAddress, one.view, ByteView(pbe, 24)) == Status::Ok && memcmp(pbe, entry + 24, 24) == 0);

  // Four samples: a 2D MS texture, and the level as a linear buffer image of samples with the software words.
  const Image ms = image_of("R8G8B8A8_UNORM", 100, 70, 4);
  CHECK(agx_spilled_target_descriptors(ms.desc, ms.plan, kImageAddress, ms.view, ByteView(entry, sizeof(entry))) == Status::Ok);
  CHECK(cs::unpack(ConstByteView(entry, 24), &t) && t.dimension == cs::TextureDimension::k2DMultisampled && t.samples == cs::SampleCount::k4);
  CHECK(cs::unpack(ConstByteView(entry + 24, 24), &p));
  const AgxLevelPlan& level = ms.plan.level[0];
  const uint64_t samples_total = level.bytes / 4;
  CHECK(p.dimension == cs::TextureDimension::k2D && p.layout == cs::Layout::kLinear && p.width == kAgxBufferTextureWidth);
  CHECK(p.height == (samples_total + kAgxBufferTextureWidth - 1) / kAgxBufferTextureWidth && p.buffer == kImageAddress + level.offset);
  CHECK(p.stride.value == kAgxBufferTextureWidth * 4 - 4 && !p.extended);
  CHECK(p.aligned_width_msaa_sw.value == static_cast<uint64_t>(level.tiles_per_row) * level.tile_width);
  CHECK(p.sample_count_log2_sw.value == 2 && p.tile_width_sw.value == level.tile_width && p.tile_height_sw.value == level.tile_height);
  CHECK(p.layer_stride_sw.value == ms.plan.layer_stride);

  // The ordinary multisampled PBE no longer writes the level offset over the aligned width (they share bits 128..154).
  CHECK(agx_pbe_descriptor(ms.desc, ms.plan, kImageAddress, ms.view, ByteView(pbe, 24)) == Status::Ok && cs::unpack(ConstByteView(pbe, 24), &p) &&
        p.aligned_width_msaa_sw.value == static_cast<uint64_t>(level.tiles_per_row) * level.tile_width);

  // Refusals: too small an entry, a compressed image, a view of several layers or levels, a 3D image, a wrong dimension, sparse,
  // a linear multisampled image (planned as one sample), sample count 8.
  CHECK(agx_spilled_target_descriptors(one.desc, one.plan, kImageAddress, one.view, ByteView(entry, 47)) == Status::Invalid);
  Image compressed = image_of("R8G8B8A8_UNORM", 100, 70, 1);
  compressed.desc.compressed = true;
  CHECK(agx_plan_image(compressed.desc, &compressed.plan) == Status::Ok && compressed.plan.compressed);
  CHECK(agx_spilled_target_descriptors(compressed.desc, compressed.plan, kImageAddress, compressed.view, ByteView(entry, 48)) == Status::Invalid);
  AgxView bad = one.view;
  bad.layer_count = 2;
  CHECK(agx_spilled_target_descriptors(one.desc, one.plan, kImageAddress, bad, ByteView(entry, 48)) == Status::Invalid);
  bad = one.view;
  bad.level_count = 2;
  CHECK(agx_spilled_target_descriptors(one.desc, one.plan, kImageAddress, bad, ByteView(entry, 48)) == Status::Invalid);
  bad = one.view;
  bad.dimension = cs::TextureDimension::k2DArray;
  CHECK(agx_spilled_target_descriptors(one.desc, one.plan, kImageAddress, bad, ByteView(entry, 48)) == Status::Invalid);
  bad = one.view;
  bad.sparse = true;
  CHECK(agx_spilled_target_descriptors(one.desc, one.plan, kImageAddress, bad, ByteView(entry, 48)) == Status::Invalid);
  bad = ms.view;
  bad.format = nullptr;
  CHECK(agx_spilled_target_descriptors(ms.desc, ms.plan, kImageAddress, bad, ByteView(entry, 48)) == Status::Invalid);
  AgxImageDesc three = one.desc;
  three.kind = AgxImageKind::D3;
  CHECK(agx_spilled_target_descriptors(three, one.plan, kImageAddress, one.view, ByteView(entry, 48)) == Status::Invalid);
  AgxImageDesc eight = ms.desc;
  eight.samples = 8;
  CHECK(agx_spilled_target_descriptors(eight, ms.plan, kImageAddress, ms.view, ByteView(entry, 48)) == Status::Invalid);
  CHECK(agx_spilled_target_descriptors(ms.desc, ms.plan, kImageAddress + 8, ms.view, ByteView(entry, 48)) == Status::Invalid);   // misaligned
  // A plan that does not belong to the description (element bytes of one sample for a four-sample image).
  CHECK(agx_spilled_target_descriptors(ms.desc, one.plan, kImageAddress, ms.view, ByteView(entry, 48)) == Status::Invalid);
  // A non-renderable format.
  Image bc = ms;
  bc.view.format = agx_format("BC1_RGB_UNORM");
  if (bc.view.format) CHECK(agx_spilled_target_descriptors(bc.desc, bc.plan, kImageAddress, bc.view, ByteView(entry, 48)) == Status::Invalid);
}

void test_epilog_one_sample() {
  // Target 0 in the tilebuffer, target 1 spilled: target 0 by st_tile, target 1 by imgw through the PBE at heap byte 72.
  const AgxTilebufferLayout tib = spilled_layout(2, 0x2, 1);
  const gpu::ShaderMetadata md = fragment_metadata(0x3, false);
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &md;
  key.targets[0] = key.targets[1] = unorm_target();
  ByteBuffer code(g_arena);
  uint32_t halves = 0, spilled = 0;
  const char* message = nullptr;
  CHECK(agx_fragment_epilog(key, code, &halves, &message, &spilled) == ShaderError::None);
  CHECK(spilled == 0x2 && halves >= 2 * (kAgxSpillLastRegister + 1) && halves % 8 == 0 && halves <= 256);
  const Image im = image_of("R8G8B8A8_UNORM", 100, 70, 1);
  struct Pixel {
    uint32_t x, y;
    bool inside;
  };
  const Pixel pixels[] = {{5, 7, true}, {99, 69, true}, {100, 7, false}, {5, 70, false}, {127, 127, false}, {0, 0, true}};
  for (const Pixel& px : pixels) {
    Machine m;
    m.set_heap_uniform();
    bind(m, 1, im);
    m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = static_cast<uint16_t>(px.x);
    m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = static_cast<uint16_t>(px.y);
    colours(m, 0, 0.1f, 0.2f, 0.3f, 0.4f);
    colours(m, 1, 0.5f, 0.6f, 0.7f, 0.8f);
    CHECK(run(m, code.view()));
    CHECK(m.tiles.size() == 1 && m.reads.empty());
    CHECK(m.writes.size() == (px.inside ? 1u : 0u));
    if (m.writes.size() == 1) {
      const Machine::Write& w = m.writes[0];
      CHECK(w.handle == agx_spill_pbe_offset(1) && w.x == px.x && w.y == px.y && w.dim == static_cast<uint32_t>(AgxDim::V2d));
      CHECK(w.coherency == static_cast<uint32_t>(AgxCoherent::Incoherent));
      CHECK(bitsf(w.value[0]) == 0.5f && bitsf(w.value[3]) == 0.8f);
    }
    // The pixel wait comes before any write.
    CHECK(!m.pixwaits.empty() && m.pixwaits.back() == 0xC);
  }

  // A program that discards: with one sample its mask in r1l decides.
  const gpu::ShaderMetadata discards = fragment_metadata(0x2, true);
  key.fragment = &discards;
  code.clear();
  CHECK(agx_fragment_epilog(key, code, &halves, &message, &spilled) == ShaderError::None && spilled == 0x2);
  for (uint32_t live = 0; live < 2; ++live) {
    Machine m;
    m.set_heap_uniform();
    bind(m, 1, im);
    m.h[kAgxSampleMaskHalf] = live ? 0xFF : 0;
    const bool ran = run(m, code.view());
    if (!ran || m.writes.size() != live) printf("  live %u: ran %d writes %zu bad %d stopped %d traps %u r0l %u\n", live, ran, m.writes.size(), m.bad, m.stopped, m.traps, m.h[0]);
    CHECK(ran && m.writes.size() == live);
  }
}

void test_epilog_multisampled() {
  // A four-sample spilled target, every sample's index checked against the layout for pixels across tile edges, uncovered samples
  // skipped (the input coverage less the discarded samples).
  const AgxTilebufferLayout tib = spilled_layout(1, 0x1, 4);
  const gpu::ShaderMetadata md = fragment_metadata(0x1, true);
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &md;
  key.targets[0] = unorm_target();
  ByteBuffer code(g_arena);
  uint32_t halves = 0, spilled = 0;
  const char* message = nullptr;
  CHECK(agx_fragment_epilog(key, code, &halves, &message, &spilled) == ShaderError::None && spilled == 1);
  const char* formats[] = {"R8G8B8A8_UNORM", "R16G16B16A16_FLOAT", "R32G32B32A32_FLOAT", "R8_UNORM"};
  const AgxLayout layouts[] = {AgxLayout::GpuTiled, AgxLayout::Twiddled};
  for (const char* format : formats) {
    for (AgxLayout layout : layouts) {
      const Image im = image_of(format, 300, 170, 4, layout);
      const uint32_t bytes_per_sample = im.plan.element_bytes / 4;
      const AgxLevelPlan& level = im.plan.level[0];
      const uint32_t xs[] = {0, 1, level.tile_width - 1, level.tile_width, level.tile_width + 3, 299};
      const uint32_t ys[] = {0, 2, level.tile_height - 1, level.tile_height, 169};
      for (uint32_t x : xs) {
        for (uint32_t y : ys) {
          Machine m;
          m.set_heap_uniform();
          bind(m, 0, im);
          m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = static_cast<uint16_t>(x);
          m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = static_cast<uint16_t>(y);
          m.sr[static_cast<uint32_t>(AgxSr::InputSampleMask)] = 0xD;   // samples 0, 2, 3
          m.h[kAgxSampleMaskHalf] = 0xB;                                // sample 2 discarded
          colours(m, 0, 1.0f, 0.0f, 0.5f, 1.0f);
          if (x >= 300 || y >= 170) continue;
          const bool ran = run(m, code.view());
          CHECK(ran);
          if (m.writes.size() != 2) printf("  %s layout %u (%u, %u) tile %ux%u: ran %d writes %zu bad %d\n", format, static_cast<uint32_t>(layout), x, y, level.tile_width, level.tile_height, ran, m.writes.size(), m.bad);
          uint64_t offset = 0;
          CHECK(agx_element_offset(im.plan, 0, 0, x, y, &offset));
          const uint64_t first = (offset - level.offset) / bytes_per_sample;
          CHECK(m.writes.size() == 2);
          const uint32_t want[2] = {0, 3};
          for (uint32_t k = 0; k < m.writes.size() && k < 2; ++k) {
            const uint64_t index = static_cast<uint64_t>(m.writes[k].y) * kAgxBufferTextureWidth + m.writes[k].x;
            CHECK(index == first + want[k] && m.writes[k].x < kAgxBufferTextureWidth && m.writes[k].handle == agx_spill_pbe_offset(0));
            CHECK(m.writes[k].dim == static_cast<uint32_t>(AgxDim::V2d) && bitsf(m.writes[k].value[2]) == 0.5f);
          }
        }
      }
      // Outside the image: nothing.
      Machine out;
      out.set_heap_uniform();
      bind(out, 0, im);
      out.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 300;
      out.sr[static_cast<uint32_t>(AgxSr::InputSampleMask)] = 0xF;
      out.h[kAgxSampleMaskHalf] = 0xFF;
      CHECK(run(out, code.view()) && out.writes.empty());
    }
  }
  // A large image whose indices pass 16384: the row of the buffer image.
  const Image big = image_of("R8G8B8A8_UNORM", 1000, 900, 2);
  const AgxTilebufferLayout tib2 = spilled_layout(1, 0x1, 2);
  key.layout = &tib2;
  code.clear();
  CHECK(agx_fragment_epilog(key, code, &halves, &message, &spilled) == ShaderError::None);
  Machine m;
  m.set_heap_uniform();
  bind(m, 0, big);
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 999;
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 899;
  m.sr[static_cast<uint32_t>(AgxSr::InputSampleMask)] = 0x3;
  m.h[kAgxSampleMaskHalf] = 0xFF;
  CHECK(run(m, code.view()) && m.writes.size() == 2);
  uint64_t offset = 0;
  CHECK(agx_element_offset(big.plan, 0, 0, 999, 899, &offset));
  const uint64_t first = (offset - big.plan.level[0].offset) / 4;
  CHECK(first > kAgxBufferTextureWidth);
  for (uint32_t k = 0; k < m.writes.size() && k < 2; ++k)
    CHECK(static_cast<uint64_t>(m.writes[k].y) * kAgxBufferTextureWidth + m.writes[k].x == first + k);
}

void test_epilog_blend() {
  // Source-alpha blending on a spilled target: the destination is read through the texture descriptor (heap byte 0, the texel-fetch
  // sampler) for each sample and blended before the write.
  const AgxTilebufferLayout tib = spilled_layout(1, 0x1, 2);
  const gpu::ShaderMetadata md = fragment_metadata(0x1, false);
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &md;
  key.targets[0] = unorm_target();
  key.targets[0].blend = {true, AgxBlendOp::Add, AgxBlendFactor::SrcAlpha, AgxBlendFactor::OneMinusSrcAlpha,
                          AgxBlendOp::Add, AgxBlendFactor::One, AgxBlendFactor::Zero};
  ByteBuffer code(g_arena);
  uint32_t halves = 0;
  const char* message = nullptr;
  // Without the texel-fetch sampler the read cannot be made.
  CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::BadArgument);
  key.txf_sampler_state = 3;
  code.clear();
  CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::None);
  const Image im = image_of("R8G8B8A8_UNORM", 64, 64, 2);
  Machine m;
  m.set_heap_uniform();
  bind(m, 0, im);
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 10;
  m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 20;
  m.sr[static_cast<uint32_t>(AgxSr::InputSampleMask)] = 0x3;
  colours(m, 0, 1.0f, 0.5f, 0.0f, 0.25f);
  for (uint32_t s = 0; s < 2; ++s)
    for (uint32_t c = 0; c < 4; ++c) m.image[s][c] = fbits(s == 0 ? 0.0f : 1.0f);
  CHECK(run(m, code.view()));
  CHECK(m.reads.size() == 2 && m.writes.size() == 2);
  for (uint32_t s = 0; s < m.reads.size() && s < 2; ++s) {
    const Machine::Read& r = m.reads[s];
    CHECK(r.handle == agx_spill_texture_offset(0) && r.ss == 3 && r.dim == static_cast<uint32_t>(AgxDim::V2dMs) && r.mask == 0xF);
    CHECK(r.x == 10 && r.y == 20 && r.sample == s);
  }
  if (m.writes.size() == 2) {
    // colour = src x 0.25 + dst x 0.75, alpha = src alpha.
    CHECK(near(bitsf(m.writes[0].value[0]), 0.25f) && near(bitsf(m.writes[0].value[1]), 0.125f) && near(bitsf(m.writes[0].value[3]), 0.25f));
    CHECK(near(bitsf(m.writes[1].value[0]), 1.0f) && near(bitsf(m.writes[1].value[1]), 0.875f) && near(bitsf(m.writes[1].value[2]), 0.75f));
  }

  // A partial write mask on a spilled target (imgw has no mask): read, merge, write the whole pixel.
  key.targets[0].blend = {};
  key.targets[0].write_mask = 0x5;
  const AgxTilebufferLayout tib1 = spilled_layout(1, 0x1, 1);
  key.layout = &tib1;
  code.clear();
  CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::None);
  const Image one = image_of("R8G8B8A8_UNORM", 64, 64, 1);
  Machine p;
  p.set_heap_uniform();
  bind(p, 0, one);
  colours(p, 0, 1.0f, 2.0f, 3.0f, 4.0f);
  for (uint32_t c = 0; c < 4; ++c) p.image[0][c] = fbits(10.0f + static_cast<float>(c));
  CHECK(run(p, code.view()) && p.reads.size() == 1 && p.writes.size() == 1);
  if (p.writes.size() == 1 && p.reads.size() == 1) {
    CHECK(p.reads[0].dim == static_cast<uint32_t>(AgxDim::V2d));
    CHECK(bitsf(p.writes[0].value[0]) == 1.0f && bitsf(p.writes[0].value[1]) == 11.0f && bitsf(p.writes[0].value[2]) == 3.0f &&
          bitsf(p.writes[0].value[3]) == 13.0f);
  }
  // A sampler state register past the 16 of the program is refused.
  key.txf_sampler_state = 16;
  code.clear();
  CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::BadArgument);
}

void test_background_clear() {
  // A cleared spilled target: its colour from u4 + 8i, written to every sample of each pixel inside the image; a cleared tilebuffer
  // target beside it keeps its st_tile.
  for (uint32_t samples : {1u, 4u}) {
    const AgxTilebufferLayout tib = spilled_layout(2, 0x2, samples);
    AgxBackgroundKey key;
    key.layout = &tib;
    key.op[0] = key.op[1] = AgxBackgroundOp::Clear;
    key.targets[0] = key.targets[1] = {static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4};
    ByteBuffer code(g_arena);
    AgxTileProgramInfo info;
    const char* message = nullptr;
    CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None);
    CHECK(info.uses_spilled_heap && info.uniform_halves == kAgxClearUniformBase + 2 * kAgxClearUniformStride && !info.uses_sampler);
    CHECK(info.general_halves >= 2 * (kAgxSpillLastRegister + 1));
    const Image im = image_of("R8G8B8A8_UNORM", 40, 30, samples);
    for (uint32_t inside = 0; inside < 2; ++inside) {
      Machine m;
      m.set_heap_uniform();
      bind(m, 1, im);
      for (uint32_t c = 0; c < 4; ++c) {
        m.uniform32(kAgxClearUniformBase + 2 * c, fbits(0.1f * static_cast<float>(c)));
        m.uniform32(kAgxClearUniformBase + kAgxClearUniformStride + 2 * c, fbits(0.5f + 0.1f * static_cast<float>(c)));
      }
      m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = inside ? 39 : 40;
      m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 29;
      CHECK(run(m, code.view()) && m.tiles.size() == 1);
      CHECK(m.writes.size() == (inside ? samples : 0u));
      for (uint32_t k = 0; k < m.writes.size(); ++k) {
        CHECK(m.writes[k].handle == agx_spill_pbe_offset(1) && near(bitsf(m.writes[k].value[0]), 0.5f) && near(bitsf(m.writes[k].value[3]), 0.8f));
        if (samples == 1) CHECK(m.writes[k].x == 39 && m.writes[k].y == 29);
      }
      if (samples == 4 && m.writes.size() == 4) {
        uint64_t offset = 0;
        CHECK(agx_element_offset(im.plan, 0, 0, 39, 29, &offset));
        const uint64_t first = (offset - im.plan.level[0].offset) / 4;
        for (uint32_t k = 0; k < 4; ++k) CHECK(static_cast<uint64_t>(m.writes[k].y) * kAgxBufferTextureWidth + m.writes[k].x == first + k);
      }
    }
    // The USC block loads u0..u3 from the heap pointer, and refuses without it.
    AgxTileProgramResources res;
    res.code = 0x1000;
    res.uniforms = 0x1'0000'1000;
    uint8_t block[160] = {};
    uint32_t bytes = 0, rsrc = 0;
    CHECK(agx_tile_program_usc(info, tib, res, ByteView(block, sizeof(block)), &bytes, &rsrc) == Status::Invalid);
    res.spilled_heap = 0x1'0000'2000;
    const Status us = agx_tile_program_usc(info, tib, res, ByteView(block, sizeof(block)), &bytes, &rsrc);
    if (us != Status::Ok) printf("  usc %u halves %u uniforms %u\n", static_cast<uint32_t>(us), info.general_halves, info.uniform_halves);
    CHECK(us == Status::Ok);
    bool heap_record = false;
    uint32_t walked = 0;
    CHECK(agx_walk_usc(ConstByteView(block, bytes), [&](const AgxUscEntry& e, ConstByteView record) {
            cs::USCUniform u;
            if (e.kind == AgxUscRecord::Uniform && cs::unpack(record, &u) && u.start_halfs == 0)
              heap_record = u.size_halfs == 4 && u.buffer == res.spilled_heap;
            return true;
          }, &walked) == Status::Ok);
    CHECK(heap_record && walked == bytes);
  }
  // Loads of a spilled target stay skipped (its contents are in memory), and the partial program leaves a spilled clear alone.
  const AgxTilebufferLayout tib = spilled_layout(2, 0x2, 1);
  AgxBackgroundKey key;
  key.layout = &tib;
  key.op[1] = AgxBackgroundOp::Load;
  key.targets[0] = key.targets[1] = {static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4};
  ByteBuffer code(g_arena);
  AgxTileProgramInfo info;
  const char* message = nullptr;
  CHECK(agx_background_program(key, code, &info, &message) == ShaderError::None && !info.uses_spilled_heap);
  key.op[1] = AgxBackgroundOp::Clear;
  CHECK(agx_partial_background_program(key, code, &info, &message) == ShaderError::None && !info.uses_spilled_heap);
}

void test_out_of_memory() {
  const AgxTilebufferLayout tib = spilled_layout(2, 0x3, 4);
  const gpu::ShaderMetadata md = fragment_metadata(0x3, true);
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &md;
  key.targets[0] = key.targets[1] = unorm_target();
  key.targets[1].write_mask = 0x3;
  key.txf_sampler_state = 0;
  for (uint32_t n = 0; n < 48; ++n) {
    ByteBuffer code(g_arena);
    uint32_t halves = 0;
    const char* message = nullptr;
    g_arena.fail_after(n);
    const ShaderError e = agx_fragment_epilog(key, code, &halves, &message);
    g_arena.clear_failures();
    CHECK(e == ShaderError::None || e == ShaderError::OutOfMemory);
  }
}

}  // namespace

int main() {
  test_descriptors();
  test_epilog_one_sample();
  test_epilog_multisampled();
  test_epilog_blend();
  test_background_clear();
  test_out_of_memory();
  if (g_failed) {
    printf("AgxSpilledTargetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxSpilledTargetTest: all passed\n");
  return 0;
}
