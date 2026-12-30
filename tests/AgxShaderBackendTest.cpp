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

// The AGX shader backend (Agx.md 11.9): TGSI programs compiled, decoded with the G5a decoder and run on a one-thread model of the
// instructions (the register file in halves, uniform registers, the nesting counter r0l and its execution rule, st_var, iter/ldcf from
// given coefficients, texture sampling, the tilebuffer and sample instructions). Every arithmetic, comparison, integer, conversion and
// control-flow instruction of the parser's TGSI is checked against the host's result; the calling conventions (attributes in
// r(8 + 4a + c), vertex output slots, colours in r(4 + 4i), depth in r2, the sample mask in r1l, constants after the convention block)
// and the metadata words; the fragment epilog and the varying linkage; and every refusal (stage, standalone fragment programs, array
// textures, constant and register limits, code size, out of memory, outputs without a place).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"

using namespace hardware::agx;
namespace gpu = hardware::gpu;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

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
uint16_t half_bits(float f) {
  const _Float16 h = static_cast<_Float16>(f);
  uint16_t b;
  memcpy(&b, &h, 2);
  return b;
}
bool near(float a, float b, float tolerance = 1e-5f) { return fabsf(a - b) <= tolerance * (1.0f + fabsf(b)); }

// ------------------------------------------------------------------------------------------------------------- the instruction model

struct Machine {
  uint16_t h[256] = {};
  uint16_t u[512] = {};
  float cf_value[64] = {};          // what iter/iterproj give for each coefficient register
  float cf_plane[64][3] = {};       // what ldcf loads
  uint16_t sr[256] = {};
  float texel[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  // Records.
  uint32_t slots[200] = {};
  bool slot_written[200] = {};
  int last_slot = -1;
  int vars_after_last = 0;
  struct Sample {
    uint32_t dim = 0, ts = 0, ss = 0, lod_type = 0, coords = 0;
    float coord[4] = {};
    uint32_t raw[4] = {};
    uint16_t lod = 0;
    bool waited = false;
  };
  std::vector<Sample> samples;
  struct Tile {
    uint32_t offset, format, mask;
    uint32_t value[4];
    uint32_t samples;
  };
  std::vector<Tile> tiles;
  std::vector<Tile> tile_loads;      // ld_tile: what was asked for (value unused)
  uint32_t tile_dst[4][4] = {};      // what ld_tile returns, per sample (sample 0 for a mask of all samples)
  std::vector<std::pair<uint32_t, uint32_t>> sample_masks;   // (targets, live)
  std::vector<std::pair<uint32_t, uint32_t>> zs;             // (targets, depth bits)
  std::vector<uint32_t> pixwaits;
  std::vector<AgxOp> trace;
  bool stopped = false;
  bool bad = false;
  int waits_pending = 0;

  uint32_t r(uint32_t reg) const { return h[2 * reg] | static_cast<uint32_t>(h[2 * reg + 1]) << 16; }
  void set(uint32_t reg, uint32_t v) {
    h[2 * reg] = static_cast<uint16_t>(v);
    h[2 * reg + 1] = static_cast<uint16_t>(v >> 16);
  }
  float rf(uint32_t reg) const { return bitsf(r(reg)); }
  void setf(uint32_t reg, float f) { set(reg, fbits(f)); }

  uint32_t rd(const AgxOperand& o) const {
    switch (o.kind) {
      case AgxValueKind::Reg:
        if (o.size == 16) return h[o.value];
        return h[o.value] | static_cast<uint32_t>(h[o.value + 1]) << 16;
      case AgxValueKind::Uniform:
        if (o.size == 16) return u[o.value];
        return u[o.value] | static_cast<uint32_t>(u[o.value + 1]) << 16;
      case AgxValueKind::Imm:
        return o.value;
      default:
        return 0;
    }
  }
  float fl(const AgxOperand& o) const {
    uint32_t b = rd(o);
    if (o.abs) b &= 0x7FFFFFFFu;
    if (o.neg) b ^= 0x80000000u;
    return bitsf(b);
  }
  void wr(const AgxOperand& o, uint64_t v) {
    if (o.kind != AgxValueKind::Reg) {
      bad = true;
      return;
    }
    const uint32_t halves = o.size / 16;
    for (uint32_t k = 0; k < halves; ++k) h[o.value + k] = static_cast<uint16_t>(v >> (16 * k));
  }
  void wrf(const AgxOperand& dest, float f, bool sat) {
    if (sat) f = f != f ? 0.0f : f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    if (dest.size == 16) wr(dest, half_bits(f));
    else wr(dest, fbits(f));
  }
};

bool fcond(uint32_t cond, float a, float b) {
  bool v;
  switch (cond & 7) {
    case 0: v = a == b; break;
    case 1: v = a < b; break;
    case 2: v = a > b; break;
    case 3: v = !isnan(a) && (isnan(b) || a < b); break;
    case 5: v = a >= b; break;
    case 6: v = a <= b; break;
    case 7: v = !isnan(a) && (isnan(b) || a > b); break;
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

// Runs `code` from its start until stop or its end.
bool run(Machine& m, ConstByteView code) {
  uint32_t pc = 0;
  for (uint32_t steps = 0; pc < code.size() && steps < 100000; ++steps) {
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
    m.trace.push_back(d.op);
    pc += d.length;
    const uint16_t r0l = m.h[0];
    const bool active = r0l == 0;
    const bool sat = fv(AgxField::Saturate) != 0;
    switch (d.op) {
      case AgxOp::IfFcmp: case AgxOp::IfIcmp: {
        const uint32_t nest = fv(AgxField::Nest), cond = fv(AgxField::Cond);
        if (r0l != 0) {
          m.h[0] = static_cast<uint16_t>(r0l + nest);
        } else {
          const bool c = d.op == AgxOp::IfFcmp ? fcond(cond, m.fl(ops[0]), m.fl(ops[1])) : icond(cond, m.rd(ops[0]), m.rd(ops[1]));
          if (!c) m.h[0] = static_cast<uint16_t>(nest);
        }
        continue;
      }
      case AgxOp::ElseFcmp: case AgxOp::ElseIcmp: {
        const uint32_t cond = fv(AgxField::Cond);
        if (r0l == 0) {
          m.h[0] = 1;
        } else if (r0l == 1) {
          const bool c = d.op == AgxOp::ElseFcmp ? fcond(cond, m.fl(ops[0]), m.fl(ops[1])) : icond(cond, m.rd(ops[0]), m.rd(ops[1]));
          m.h[0] = c ? 0 : 1;
        }
        continue;
      }
      case AgxOp::PopExec: {
        const uint32_t nest = fv(AgxField::Nest);
        m.h[0] = static_cast<uint16_t>(r0l > nest ? r0l - nest : 0);
        continue;
      }
      case AgxOp::Stop:
        m.stopped = true;
        return true;
      case AgxOp::Trap:
        return false;
      default:
        break;
    }
    if (!active) {
      if (d.op == AgxOp::Ldimm16 && ops[0].value == 0) m.h[0] = static_cast<uint16_t>(fv(AgxField::Imm));   // writes to r0l itself
      continue;
    }
    switch (d.op) {
      case AgxOp::Ldimm16: case AgxOp::Ldimm32: m.wr(ops[0], fv(AgxField::Imm)); break;
      case AgxOp::Mov: m.wr(ops[0], m.rd(ops[1])); break;
      case AgxOp::Not: m.wr(ops[0], ~m.rd(ops[1])); break;
      case AgxOp::And: m.wr(ops[0], m.rd(ops[1]) & m.rd(ops[2])); break;
      case AgxOp::Or: m.wr(ops[0], m.rd(ops[1]) | m.rd(ops[2])); break;
      case AgxOp::Xor: m.wr(ops[0], m.rd(ops[1]) ^ m.rd(ops[2])); break;
      case AgxOp::Fadd: m.wrf(ops[0], m.fl(ops[1]) + m.fl(ops[2]), sat); break;
      case AgxOp::Fmul: m.wrf(ops[0], m.fl(ops[1]) * m.fl(ops[2]), sat); break;
      case AgxOp::Ffma: m.wrf(ops[0], fmaf(m.fl(ops[1]), m.fl(ops[2]), m.fl(ops[3])), sat); break;
      case AgxOp::Floor: m.wrf(ops[0], floorf(m.fl(ops[1])), sat); break;
      case AgxOp::Ceil: m.wrf(ops[0], ceilf(m.fl(ops[1])), sat); break;
      case AgxOp::Trunc: m.wrf(ops[0], truncf(m.fl(ops[1])), sat); break;
      case AgxOp::Rint: m.wrf(ops[0], nearbyintf(m.fl(ops[1])), sat); break;
      case AgxOp::Rcp: m.wrf(ops[0], 1.0f / m.fl(ops[1]), sat); break;
      case AgxOp::Rsqrt: m.wrf(ops[0], 1.0f / sqrtf(m.fl(ops[1])), sat); break;
      case AgxOp::Log2: m.wrf(ops[0], log2f(m.fl(ops[1])), sat); break;
      case AgxOp::Exp2: m.wrf(ops[0], exp2f(m.fl(ops[1])), sat); break;
      case AgxOp::Sinr: case AgxOp::Sinc: m.wrf(ops[0], m.fl(ops[1]), false); break;   // semantics not modelled
      case AgxOp::Fcsel:
        m.wr(ops[0], fcond(fv(AgxField::Condition), m.fl(ops[1]), m.fl(ops[2])) ? m.rd(ops[3]) : m.rd(ops[4]));
        break;
      case AgxOp::Icsel:
        m.wr(ops[0], icond(fv(AgxField::Condition), m.rd(ops[1]), m.rd(ops[2])) ? m.rd(ops[3]) : m.rd(ops[4]));
        break;
      case AgxOp::Iadd: m.wr(ops[0], m.rd(ops[1]) + m.rd(ops[2])); break;
      case AgxOp::Isub: m.wr(ops[0], m.rd(ops[1]) - m.rd(ops[2])); break;
      case AgxOp::Imul:
        if (ops[0].size == 64) m.wr(ops[0], static_cast<uint64_t>(m.rd(ops[1])) * m.rd(ops[2]));
        else m.wr(ops[0], m.rd(ops[1]) * m.rd(ops[2]));
        break;
      case AgxOp::Imadd: m.wr(ops[0], m.rd(ops[1]) * m.rd(ops[2]) + m.rd(ops[3])); break;
      case AgxOp::Shl: m.wr(ops[0], m.rd(ops[1]) << (m.rd(ops[2]) & 31)); break;
      case AgxOp::Shr: m.wr(ops[0], m.rd(ops[1]) >> (m.rd(ops[2]) & 31)); break;
      case AgxOp::Asr: m.wr(ops[0], static_cast<uint32_t>(static_cast<int32_t>(m.rd(ops[1])) >> (m.rd(ops[2]) & 31))); break;
      case AgxOp::FToS32: m.wr(ops[0], static_cast<uint32_t>(static_cast<int32_t>(m.fl(ops[1])))); break;
      case AgxOp::FToU32: m.wr(ops[0], static_cast<uint32_t>(m.fl(ops[1]))); break;
      case AgxOp::S32ToF: m.wrf(ops[0], static_cast<float>(static_cast<int32_t>(m.rd(ops[1]))), false); break;
      case AgxOp::U32ToF: m.wrf(ops[0], static_cast<float>(m.rd(ops[1])), false); break;
      case AgxOp::U16ToF: m.wrf(ops[0], static_cast<float>(m.rd(ops[1]) & 0xFFFF), false); break;
      case AgxOp::Mfsr: m.wr(ops[0], m.sr[fv(AgxField::Sr)]); break;
      case AgxOp::Iter: case AgxOp::Iterproj: {
        const uint32_t count = (ops[0].count_field & 3) == 0 ? 4 : ops[0].count_field & 3;
        for (uint32_t k = 0; k < count; ++k) m.set(ops[0].value / 2 + k, fbits(m.cf_value[ops[1].value + k]));
        if (d.op == AgxOp::Iterproj && ops[2].value != kAgxWCoefficient) m.bad = true;
        break;
      }
      case AgxOp::Ldcf:
        for (uint32_t k = 0; k < 3; ++k) m.set(ops[0].value / 2 + k, fbits(m.cf_plane[ops[1].value][k]));
        break;
      case AgxOp::Smpf: {
        Machine::Sample s;
        s.dim = fv(AgxField::Dim);
        s.lod_type = fv(AgxField::LodType);
        s.ts = ops[2].value;
        s.ss = ops[3].value;
        for (uint32_t k = 0; k < 4; ++k) {
          s.coord[k] = m.rf(ops[4].value / 2 + k);
          s.raw[k] = m.rd(AgxOperand::reg(ops[4].value + 2 * k, 32));
        }
        if (ops[5].kind == AgxValueKind::Reg) s.lod = static_cast<uint16_t>(m.rd(ops[5]));
        m.samples.push_back(s);
        for (uint32_t k = 0; k < 4; ++k) m.setf(ops[0].value / 2 + k, m.texel[k]);
        break;
      }
      case AgxOp::Wait:
        if (!m.samples.empty()) m.samples.back().waited = true;
        break;
      case AgxOp::StVar: {
        const uint32_t slot = ops[1].value;
        if (slot >= 200 || m.last_slot >= 0) {
          m.bad = true;
          break;
        }
        m.slots[slot] = m.rd(ops[0]);
        m.slot_written[slot] = true;
        if (fv(AgxField::Last)) m.last_slot = static_cast<int>(slot);
        break;
      }
      case AgxOp::Pixwait: m.pixwaits.push_back(fv(AgxField::I)); break;
      case AgxOp::SampleMask: m.sample_masks.push_back({m.rd(ops[0]), m.rd(ops[1])}); break;
      case AgxOp::ZsEmit: m.zs.push_back({m.rd(ops[0]), m.rd(ops[1])}); break;
      case AgxOp::StTile: {
        Machine::Tile t{fv(AgxField::Offset), fv(AgxField::Format), fv(AgxField::Mask), {}, ops[2].value};
        for (uint32_t k = 0; k < 4; ++k) t.value[k] = m.r(ops[0].value / 2 + k);
        m.tiles.push_back(t);
        break;
      }
      case AgxOp::LdTile: {
        Machine::Tile t{fv(AgxField::Offset), fv(AgxField::Format), fv(AgxField::Mask), {}, ops[2].value};
        if (ops[0].mask != t.mask || ops[0].size != 32) m.bad = true;
        const uint32_t sample = t.samples == 0xFF ? 0 : static_cast<uint32_t>(__builtin_ctz(t.samples | 0x10));
        if (sample > 3 || (t.samples != 0xFF && (t.samples & (t.samples - 1)) != 0)) {
          m.bad = true;
          break;
        }
        for (uint32_t k = 0; k < static_cast<uint32_t>(__builtin_popcount(t.mask)); ++k) m.set(ops[0].value / 2 + k, m.tile_dst[sample][k]);
        m.tile_loads.push_back(t);
        break;
      }
      default:
        printf("  model: no %s\n", info.mnemonic);
        return false;
    }
  }
  return !m.bad;
}

// ------------------------------------------------------------------------------------------------------------------------- helpers

struct Compiled {
  gpu::ShaderBinary binary{g_arena};
  ShaderError error = ShaderError::None;
  const uint32_t* target() const { return binary.metadata.target; }
};

void compile(Compiled& c, const std::string& text, gpu::ShaderBackendStage stage, gpu::ShaderOptions options = {}) {
  const AgxShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text.c_str());
  if (stage == gpu::ShaderBackendStage::Fragment) options.standalone = false;
  c.error = backend.compile(source, options, c.binary);
  if (c.error != ShaderError::None && getenv("AGX_DEBUG")) printf("  compile: %s: %s (line %u)\n", gpu::shader_error_name(c.error), c.binary.message, c.binary.line);
}

// A vertex program with IN[0..2], OUT[0] POSITION, OUT[1] GENERIC[0], CONST[0..3] and an immediate; returns OUT[1] after running.
const char* kVertexHead =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0..3]\n"
    "IMM[0] FLT32 { 0.25, -8.0, 100.0, 1.5 }\n";

struct VertexRun {
  uint32_t out[4] = {};
  bool ok = false;
  Machine m;
};

void run_vertex(VertexRun& r, const std::string& body, const uint32_t (&in)[3][4], const uint32_t (&consts)[4][4]) {
  Compiled c;
  compile(c, std::string(kVertexHead) + "MOV OUT[0], IN[0]\n" + body + "END\n", gpu::ShaderBackendStage::Vertex);
  if (c.error != ShaderError::None) {
    printf("  compile: %s (%s)\n", gpu::shader_error_name(c.error), c.binary.message);
    return;
  }
  for (uint32_t a = 0; a < 3; ++a)
    for (uint32_t k = 0; k < 4; ++k) r.m.set(8 + 4 * a + k, in[a][k]);
  const uint32_t base = c.target()[kAgxTargetConstantBase];
  for (uint32_t i = 0; i < 4; ++i)
    for (uint32_t k = 0; k < 4; ++k) {
      r.m.u[base + 8 * i + 2 * k] = static_cast<uint16_t>(consts[i][k]);
      r.m.u[base + 8 * i + 2 * k + 1] = static_cast<uint16_t>(consts[i][k] >> 16);
    }
  r.ok = run(r.m, c.binary.code.view()) && r.m.stopped && r.m.last_slot == 7;
  for (uint32_t k = 0; k < 4; ++k) r.out[k] = r.m.slots[4 + k];
}

struct FloatCase {
  const char* body;
  float in[3][4];
  float consts[4][4];
  float expect[4];
  float tolerance;
};

bool float_case(const FloatCase& t) {
  uint32_t in[3][4], consts[4][4];
  for (uint32_t a = 0; a < 3; ++a)
    for (uint32_t k = 0; k < 4; ++k) in[a][k] = fbits(t.in[a][k]);
  for (uint32_t a = 0; a < 4; ++a)
    for (uint32_t k = 0; k < 4; ++k) consts[a][k] = fbits(t.consts[a][k]);
  VertexRun r;
  run_vertex(r, t.body, in, consts);
  bool ok = r.ok;
  for (uint32_t k = 0; k < 4; ++k) {
    const float got = bitsf(r.out[k]);
    if (isnan(t.expect[k]) ? !isnan(got) : !near(got, t.expect[k], t.tolerance)) ok = false;
  }
  if (!ok) printf("  case %s: got %g %g %g %g\n", t.body, bitsf(r.out[0]), bitsf(r.out[1]), bitsf(r.out[2]), bitsf(r.out[3]));
  return ok;
}

struct IntCase {
  const char* body;
  uint32_t in[3][4];
  uint32_t expect[4];
};

bool int_case(const IntCase& t) {
  const uint32_t consts[4][4] = {};
  VertexRun r;
  run_vertex(r, t.body, t.in, consts);
  bool ok = r.ok;
  for (uint32_t k = 0; k < 4; ++k) ok &= r.out[k] == t.expect[k];
  if (!ok) printf("  case %s: got %08x %08x %08x %08x\n", t.body, r.out[0], r.out[1], r.out[2], r.out[3]);
  return ok;
}

// ------------------------------------------------------------------------------------------------------------------------- tests

void test_vertex_convention() {
  Compiled c;
  compile(c,
          "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[3]\nDCL IN[4], VERTEXID\nDCL IN[5], INSTANCEID\nDCL OUT[0], GENERIC[0]\nDCL OUT[1], PSIZE\n"
          "DCL OUT[2], POSITION\nDCL OUT[3], COLOR[1]\nDCL CONST[0..1]\nIMM[0] FLT32 { 2.0, 0.5, 0.0, 1.0 }\n"
          "MAD OUT[2], IN[0], CONST[0], CONST[1]\nMOV OUT[0], IN[3].wzyx\nMOV OUT[1].x, IMM[0].yyyy\nMOV OUT[3].xy, IN[4].xxxx\n"
          "MOV OUT[3].zw, IN[5].xxxx\nEND\n",
          gpu::ShaderBackendStage::Vertex);
  CHECK(c.error == ShaderError::None);
  const uint32_t* t = c.target();
  // Slots: position 0..3, GENERIC[0] 4..7, COLOR[1] 8..11, point size 12.
  CHECK(t[kAgxTargetVertexOutputs] == 13 && t[kAgxTargetPointSizeSlot] == 12);
  CHECK(t[kAgxTargetAttributeCount] == 4 && c.binary.metadata.attributes_used == 0x09);
  CHECK(t[kAgxTargetConstantBase] == 32 && t[kAgxTargetUniformHalves] == 32 + 16);   // 6 * 4 + 5 = 29, aligned to 8
  CHECK(t[kAgxTargetSystemValues] == 3);
  CHECK(t[kAgxTargetGeneralHalves] % 8 == 0 && t[kAgxTargetGeneralHalves] >= 2 * (8 + 16));
  CHECK(c.binary.metadata.outputs[0].location == 4 && c.binary.metadata.outputs[1].location == 12 && c.binary.metadata.outputs[2].location == 0 &&
        c.binary.metadata.outputs[3].location == 8);
  CHECK(c.binary.metadata.inputs[0].location == 0 && c.binary.metadata.inputs[3].location == 3 &&
        c.binary.metadata.inputs[4].location == gpu::ShaderLink::kNoLocation);
  CHECK(c.binary.metadata.constant_rows == 2 && c.binary.metadata.stage == gpu::ShaderBackendStage::Vertex);
  CHECK(c.binary.metadata.code_bytes == c.binary.code.size());

  Machine m;
  const float in0[4] = {1, 2, 3, 4}, in3[4] = {5, 6, 7, 8};
  for (uint32_t k = 0; k < 4; ++k) {
    m.setf(8 + k, in0[k]);
    m.setf(8 + 12 + k, in3[k]);
  }
  m.set(5, 77);   // vertex id
  m.set(6, 3);    // instance id
  const float c0[4] = {2, 2, 2, 2}, c1[4] = {0.5f, 0.5f, 0.5f, 0.5f};
  for (uint32_t k = 0; k < 4; ++k) {
    const uint32_t b0 = fbits(c0[k]), b1 = fbits(c1[k]);
    m.u[32 + 2 * k] = static_cast<uint16_t>(b0), m.u[32 + 2 * k + 1] = static_cast<uint16_t>(b0 >> 16);
    m.u[40 + 2 * k] = static_cast<uint16_t>(b1), m.u[40 + 2 * k + 1] = static_cast<uint16_t>(b1 >> 16);
  }
  CHECK(run(m, c.binary.code.view()) && m.stopped);
  CHECK(m.last_slot == 12);
  for (uint32_t s = 0; s < 13; ++s) CHECK(m.slot_written[s]);
  for (uint32_t k = 0; k < 4; ++k) CHECK(bitsf(m.slots[k]) == in0[k] * 2 + 0.5f);
  for (uint32_t k = 0; k < 4; ++k) CHECK(bitsf(m.slots[4 + k]) == in3[3 - k]);
  CHECK(m.slots[8] == 77 && m.slots[9] == 77 && m.slots[10] == 3 && m.slots[11] == 3);
  CHECK(bitsf(m.slots[12]) == 0.5f);
  // The program ends with stop and the eight traps.
  const ConstByteView code = c.binary.code.view();
  CHECK(code.size() >= 18 && code[code.size() - 18] == 0x88 && code[code.size() - 17] == 0x00 && code[code.size() - 2] == 0x08);

  // Not standalone: the same stores, no stop.
  Compiled piece;
  gpu::ShaderOptions o;
  o.standalone = false;
  compile(piece, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex, o);
  CHECK(piece.error == ShaderError::None);
  Machine pm;
  CHECK(run(pm, piece.binary.code.view()) && !pm.stopped && pm.last_slot == 3);
  // An unwritten position stores zeros.
  Compiled none;
  compile(none, "VERT\nDCL OUT[0], GENERIC[0]\nDCL IN[0]\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex);
  CHECK(none.error == ShaderError::None && none.target()[kAgxTargetVertexOutputs] == 8);
  Machine nm;
  nm.setf(8, 9.0f);
  nm.setf(0, 0);
  CHECK(run(nm, none.binary.code.view()) && nm.slots[0] == 0 && nm.slots[3] == 0 && bitsf(nm.slots[4]) == 9.0f);
}

void test_float_arithmetic() {
  const float nan = NAN;
  const FloatCase cases[] = {
      {"ADD OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {10, 20, 30, 40}}, {}, {11, 22, 33, 44}, 0},
      {"SUB OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {10, 20, 30, 40}}, {}, {-9, -18, -27, -36}, 0},
      {"MUL OUT[1], IN[1], -IN[2].wzyx\n", {{}, {1, 2, 3, 4}, {10, 20, 30, 40}}, {}, {-40, -60, -60, -40}, 0},
      {"MAD OUT[1], IN[1], CONST[0], IMM[0]\n", {{}, {1, 2, 3, 4}, {}}, {{2, 3, 4, 5}}, {2.25f, -2, 112, 21.5f}, 0},
      {"DIV OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {4, 8, 2, 16}}, {}, {0.25f, 0.25f, 1.5f, 0.25f}, 1e-6f},
      {"LRP OUT[1], IN[0], IN[1], IN[2]\n", {{0, 1, 0.5f, 0.25f}, {10, 10, 10, 10}, {2, 2, 2, 2}}, {}, {2, 10, 6, 4}, 1e-6f},
      {"MAX OUT[1], IN[1], IN[2]\n", {{}, {1, -2, nan, 4}, {0, 5, 7, nan}}, {}, {1, 5, 7, 4}, 0},
      {"MIN OUT[1], IN[1], -IN[2]\n", {{}, {1, -2, nan, 4}, {0, 5, 7, nan}}, {}, {-0.0f, -5, -7, 4}, 0},
      {"ABS OUT[1], -IN[1]\n", {{}, {1, -2, 3, -4}, {}}, {}, {1, 2, 3, 4}, 0},
      {"NEG OUT[1], |IN[1]|\n", {{}, {1, -2, 3, -4}, {}}, {}, {-1, -2, -3, -4}, 0},
      {"FRC OUT[1], IN[1]\n", {{}, {1.25f, -1.25f, 3, -0.5f}, {}}, {}, {0.25f, 0.75f, 0, 0.5f}, 1e-6f},
      {"FLR OUT[1], IN[1]\n", {{}, {1.5f, -1.5f, 3, -0.5f}, {}}, {}, {1, -2, 3, -1}, 0},
      {"CEIL OUT[1], IN[1]\n", {{}, {1.5f, -1.5f, 3, -0.5f}, {}}, {}, {2, -1, 3, -0.0f}, 0},
      {"TRUNC OUT[1], IN[1]\n", {{}, {1.5f, -1.5f, 3, -0.5f}, {}}, {}, {1, -1, 3, -0.0f}, 0},
      {"ROUND OUT[1], IN[1]\n", {{}, {1.5f, 2.5f, -1.5f, 0.4f}, {}}, {}, {2, 2, -2, 0}, 0},
      {"SSG OUT[1], IN[1]\n", {{}, {5, -3, 0, -0.0f}, {}}, {}, {1, -1, 0, 0}, 0},
      {"CMP OUT[1], IN[0], IN[1], -IN[2]\n", {{-1, 1, 0, -0.5f}, {1, 2, 3, 4}, {5, 6, 7, 8}}, {}, {1, -6, -7, 4}, 0},
      {"SEQ OUT[1], IN[1], IN[2]\n", {{}, {1, 2, nan, 4}, {1, 3, nan, 4}}, {}, {1, 0, 0, 1}, 0},
      {"SNE OUT[1], IN[1], IN[2]\n", {{}, {1, 2, nan, 4}, {1, 3, nan, 4}}, {}, {0, 1, 1, 0}, 0},
      {"SGE OUT[1], IN[1], IN[2]\n", {{}, {1, 2, nan, 5}, {1, 3, 0, 4}}, {}, {1, 0, 0, 1}, 0},
      {"SLT OUT[1], IN[1], IN[2]\n", {{}, {1, 2, nan, 5}, {1, 3, 0, 4}}, {}, {0, 1, 0, 0}, 0},
      {"SGT OUT[1], IN[1], IN[2]\n", {{}, {1, 2, nan, 5}, {1, 3, 0, 4}}, {}, {0, 0, 0, 1}, 0},
      {"SLE OUT[1], IN[1], IN[2]\n", {{}, {1, 2, nan, 5}, {1, 3, 0, 4}}, {}, {1, 1, 0, 0}, 0},
      {"DP2 OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {5, 6, 7, 8}}, {}, {17, 17, 17, 17}, 0},
      {"DP3 OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {5, 6, 7, 8}}, {}, {38, 38, 38, 38}, 0},
      {"DP4 OUT[1].xz, IN[1], IN[2]\nMOV OUT[1].yw, IN[0]\n", {{9, 9, 9, 9}, {1, 2, 3, 4}, {5, 6, 7, 8}}, {}, {70, 9, 70, 9}, 0},
      {"XPD OUT[1], IN[1], IN[2]\n", {{}, {1, 0, 0, 7}, {0, 1, 0, 7}}, {}, {0, 0, 1, 1}, 0},
      {"XPD OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 0}, {4, 5, 6, 0}}, {}, {-3, 6, -3, 1}, 0},
      {"RCP OUT[1], IN[1].yxzw\n", {{}, {4, 0.5f, 3, 4}, {}}, {}, {2, 2, 2, 2}, 1e-6f},
      {"RSQ OUT[1], IN[1]\n", {{}, {16, 0.5f, 3, 4}, {}}, {}, {0.25f, 0.25f, 0.25f, 0.25f}, 1e-6f},
      {"SQRT OUT[1], IN[1].zzzz\nSQRT OUT[1].y, IN[1].xxxx\n", {{}, {0, 0.5f, 9, 4}, {}}, {}, {3, 0, 3, 3}, 1e-6f},
      {"EX2 OUT[1], IN[1]\n", {{}, {3, 0.5f, 9, 4}, {}}, {}, {8, 8, 8, 8}, 1e-6f},
      {"LG2 OUT[1], IN[1]\n", {{}, {32, 0.5f, 9, 4}, {}}, {}, {5, 5, 5, 5}, 1e-6f},
      {"POW OUT[1], IN[1], IN[2]\n", {{}, {2, 0, 0, 0}, {10, 0, 0, 0}}, {}, {1024, 1024, 1024, 1024}, 1e-5f},
      {"MOV_SAT OUT[1], IN[1]\n", {{}, {-1, 0.5f, 2, nan}, {}}, {}, {0, 0.5f, 1, 0}, 0},
      {"ADD_SAT OUT[1], IN[1], IN[2]\n", {{}, {-1, 0.25f, 2, 0}, {0, 0.25f, 0, 0}}, {}, {0, 0.5f, 1, 0}, 0},
      {"DP3_SAT OUT[1], IN[1], IN[2]\n", {{}, {1, 1, 1, 0}, {1, 1, 1, 0}}, {}, {1, 1, 1, 1}, 0},
      // Destination is a source: every component reads the values from before the instruction.
      {"MOV TEMP[0], IN[1]\nMOV TEMP[0], TEMP[0].wzyx\nADD TEMP[0].xy, TEMP[0].yxzw, TEMP[0]\nMOV OUT[1], TEMP[0]\n",
       {{}, {1, 2, 3, 4}, {}}, {}, {7, 7, 2, 1}, 0},
      // Temporaries: many live at once, then reused.
      {"MOV TEMP[0], IN[1]\nMOV TEMP[1], IN[2]\nMUL TEMP[2], TEMP[0], TEMP[1]\nADD TEMP[3], TEMP[2], TEMP[0]\nMOV TEMP[0], IMM[0]\n"
       "ADD OUT[1], TEMP[3], TEMP[0]\n",
       {{}, {1, 2, 3, 4}, {2, 2, 2, 2}}, {}, {3.25f, -2, 109, 13.5f}, 0},
      {"MOV OUT[1], CONST[3].wzyx\n", {}, {{}, {}, {}, {1, 2, 3, 4}}, {4, 3, 2, 1}, 0},
  };
  for (const FloatCase& t : cases) CHECK(float_case(t));
}

void test_sine_sequence() {
  Compiled c;
  compile(c, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nSIN OUT[0], IN[0]\nCOS OUT[0].y, IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex);
  CHECK(c.error == ShaderError::None);
  Machine m;
  m.setf(8, 3.0f);
  CHECK(run(m, c.binary.code.view()));
  uint32_t sinr = 0, sinc = 0;
  for (const AgxOp op : m.trace) {
    sinr += op == AgxOp::Sinr;
    sinc += op == AgxOp::Sinc;
  }
  CHECK(sinr == 2 && sinc == 2);
  // The argument reaching sinr is 4 * fract(x / (2 pi)) (plus 1/4 turn for the cosine): check that reduction in the model.
  Compiled r;
  compile(r, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nCOS OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex);
  Machine rm;
  rm.setf(8, 7.0f);
  CHECK(r.error == ShaderError::None && run(rm, r.binary.code.view()));
  const double turns = 7.0 / (2 * M_PI) + 0.25;
  const float expect = static_cast<float>(4 * (turns - floor(turns)));
  // sinr and sinc are modelled as moves, so the result is the reduced argument squared.
  CHECK(near(bitsf(rm.slots[0]), expect * expect, 1e-4f));
}

void test_integer_arithmetic() {
  const IntCase cases[] = {
      {"UADD OUT[1], IN[1], IN[2]\n", {{}, {1, 0xFFFFFFFF, 7, 9}, {2, 2, 0x80000000, 1}}, {3, 1, 0x80000007, 10}},
      {"UADD OUT[1], IN[1], -IN[2]\n", {{}, {1, 5, 7, 9}, {2, 2, 1, 9}}, {0xFFFFFFFF, 3, 6, 0}},
      {"UMUL OUT[1], IN[1], IN[2]\n", {{}, {3, 0x10000, 7, 0xFFFFFFFF}, {6, 0x10000, 0, 2}}, {18, 0, 0, 0xFFFFFFFE}},
      {"UMUL_HI OUT[1], IN[1], IN[2]\n", {{}, {3, 0x10000, 0xFFFFFFFF, 0x80000000}, {6, 0x10000, 0xFFFFFFFF, 4}}, {0, 1, 0xFFFFFFFE, 2}},
      {"UMAD OUT[1], IN[1], IN[2], IN[0]\n", {{10, 20, 30, 40}, {2, 3, 4, 5}, {3, 3, 3, 3}}, {16, 29, 42, 55}},
      {"INEG OUT[1], IN[1]\n", {{}, {1, 0, 0x80000000, 0xFFFFFFFF}, {}}, {0xFFFFFFFF, 0, 0x80000000, 1}},
      {"IMAX OUT[1], IN[1], IN[2]\n", {{}, {1, 0xFFFFFFFF, 5, 0x80000000}, {2, 1, 5, 0x7FFFFFFF}}, {2, 1, 5, 0x7FFFFFFF}},
      {"IMIN OUT[1], IN[1], IN[2]\n", {{}, {1, 0xFFFFFFFF, 5, 0x80000000}, {2, 1, 5, 0x7FFFFFFF}}, {1, 0xFFFFFFFF, 5, 0x80000000}},
      {"UMAX OUT[1], IN[1], IN[2]\n", {{}, {1, 0xFFFFFFFF, 5, 0x80000000}, {2, 1, 5, 0x7FFFFFFF}}, {2, 0xFFFFFFFF, 5, 0x80000000}},
      {"UMIN OUT[1], IN[1], IN[2]\n", {{}, {1, 0xFFFFFFFF, 5, 0x80000000}, {2, 1, 5, 0x7FFFFFFF}}, {1, 1, 5, 0x7FFFFFFF}},
      {"AND OUT[1], IN[1], IN[2]\n", {{}, {0xF0F0, 0xFF, 0, 0xFFFFFFFF}, {0xFF00, 0x0F, 5, 0x12345678}}, {0xF000, 0x0F, 0, 0x12345678}},
      {"OR OUT[1], IN[1], IN[2]\n", {{}, {0xF0F0, 0xFF, 0, 0xFFFFFFFF}, {0xFF00, 0x0F, 5, 0x12345678}}, {0xFFF0, 0xFF, 5, 0xFFFFFFFF}},
      {"XOR OUT[1], IN[1], IN[2]\n", {{}, {0xF0F0, 0xFF, 0, 0xFFFFFFFF}, {0xFF00, 0x0F, 5, 0x12345678}}, {0x0FF0, 0xF0, 5, 0xEDCBA987}},
      {"NOT OUT[1], IN[1]\n", {{}, {0, 0xFF, 0xFFFFFFFF, 0x12345678}, {}}, {0xFFFFFFFF, 0xFFFFFF00, 0, 0xEDCBA987}},
      {"SHL OUT[1], IN[1], IN[2]\n", {{}, {1, 3, 0x80000001, 5}, {4, 33, 1, 0}}, {16, 6, 2, 5}},
      {"USHR OUT[1], IN[1], IN[2]\n", {{}, {16, 0x80000000, 0xFFFFFFFF, 5}, {4, 31, 36, 0}}, {1, 1, 0x0FFFFFFF, 5}},
      {"ISHR OUT[1], IN[1], IN[2]\n", {{}, {16, 0x80000000, 0xFFFFFFF0, 5}, {4, 31, 2, 0}}, {1, 0xFFFFFFFF, 0xFFFFFFFC, 5}},
      {"USEQ OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {1, 3, 3, 0}}, {0xFFFFFFFF, 0, 0xFFFFFFFF, 0}},
      {"USNE OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 3, 4}, {1, 3, 3, 0}}, {0, 0xFFFFFFFF, 0, 0xFFFFFFFF}},
      {"USLT OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 0xFFFFFFFF, 4}, {1, 3, 3, 0}}, {0, 0xFFFFFFFF, 0, 0}},
      {"USGE OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 0xFFFFFFFF, 4}, {1, 3, 3, 0}}, {0xFFFFFFFF, 0, 0xFFFFFFFF, 0xFFFFFFFF}},
      {"ISLT OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 0xFFFFFFFF, 4}, {1, 3, 3, 0}}, {0, 0xFFFFFFFF, 0xFFFFFFFF, 0}},
      {"ISGE OUT[1], IN[1], IN[2]\n", {{}, {1, 2, 0xFFFFFFFF, 4}, {1, 3, 3, 0}}, {0xFFFFFFFF, 0, 0, 0xFFFFFFFF}},
      {"UCMP OUT[1], IN[0], IN[1], IN[2]\n", {{0, 1, 0xFFFFFFFF, 0}, {5, 6, 7, 8}, {9, 10, 11, 12}}, {9, 6, 7, 12}},
      {"F2I OUT[1], IN[1]\n", {{}, {fbits(1.9f), fbits(-1.9f), fbits(100.0f), fbits(-0.5f)}, {}}, {1, 0xFFFFFFFF, 100, 0}},
      {"F2U OUT[1], IN[1]\n", {{}, {fbits(1.9f), fbits(7.0f), fbits(100.5f), fbits(0.5f)}, {}}, {1, 7, 100, 0}},
      {"I2F OUT[1], IN[1]\n", {{}, {1, 0xFFFFFFFE, 100, 0}, {}}, {fbits(1), fbits(-2), fbits(100), fbits(0)}},
      {"U2F OUT[1], IN[1]\n", {{}, {1, 0x80000000, 100, 0}, {}}, {fbits(1), fbits(2147483648.0f), fbits(100), fbits(0)}},
      {"FSEQ OUT[1], IN[1], IN[2]\n", {{}, {fbits(1), fbits(2), fbits(3), fbits(4)}, {fbits(1), fbits(3), fbits(3), fbits(0)}},
       {0xFFFFFFFF, 0, 0xFFFFFFFF, 0}},
      {"FSNE OUT[1], IN[1], IN[2]\n", {{}, {fbits(1), fbits(2), fbits(3), fbits(4)}, {fbits(1), fbits(3), fbits(3), fbits(0)}},
       {0, 0xFFFFFFFF, 0, 0xFFFFFFFF}},
      {"FSLT OUT[1], IN[1], IN[2]\n", {{}, {fbits(1), fbits(2), fbits(3), fbits(4)}, {fbits(1), fbits(3), fbits(3), fbits(0)}},
       {0, 0xFFFFFFFF, 0, 0}},
      {"FSGE OUT[1], IN[1], IN[2]\n", {{}, {fbits(1), fbits(2), fbits(3), fbits(4)}, {fbits(1), fbits(3), fbits(3), fbits(0)}},
       {0xFFFFFFFF, 0, 0xFFFFFFFF, 0xFFFFFFFF}},
      // TGSI's integer modifiers are integer operations.
      {"UADD OUT[1], |IN[1]|, IN[2]\n", {{}, {0xFFFFFFFF, 5, 0x80000001, 0}, {0, 0, 0, 0}}, {1, 5, 0x7FFFFFFF, 0}},
      {"MOV OUT[1], IN[1]\n", {{}, {0x7FC00001, 0xFFFFFFFF, 1, 0x80000000}, {}}, {0x7FC00001, 0xFFFFFFFF, 1, 0x80000000}},
  };
  for (const IntCase& t : cases) CHECK(int_case(t));
}

void test_control_flow() {
  const char* body =
      "IF IN[1].xxxx\n"
      "MOV TEMP[0], IN[2]\n"
      "UIF IN[0].yyyy\n"
      "MOV TEMP[0].y, IMM[0].zzzz\n"
      "ELSE\n"
      "MOV TEMP[0].z, IMM[0].wwww\n"
      "ENDIF\n"
      "ELSE\n"
      "MOV TEMP[0], IMM[0]\n"
      "ENDIF\n"
      "ADD TEMP[0].w, TEMP[0].wwww, IMM[0].xxxx\n"
      "MOV OUT[1], TEMP[0]\n";
  const uint32_t consts[4][4] = {};
  struct Case {
    float cond;
    uint32_t inner;
    float expect[4];
  } cases[] = {
      {1.0f, 1, {5, 100, 7, 8.25f}},
      {1.0f, 0, {5, 6, 1.5f, 8.25f}},
      {0.0f, 1, {0.25f, -8, 100, 1.75f}},
      {-0.0f, 0, {0.25f, -8, 100, 1.75f}},
      {NAN, 0, {5, 6, 1.5f, 8.25f}},
  };
  for (const Case& t : cases) {
    uint32_t in[3][4] = {{0, t.inner, 0, 0}, {fbits(t.cond), 0, 0, 0}, {fbits(5), fbits(6), fbits(7), fbits(8)}};
    VertexRun r;
    run_vertex(r, body, in, consts);
    CHECK(r.ok && r.m.h[0] == 0);
    for (uint32_t k = 0; k < 4; ++k) CHECK(bitsf(r.out[k]) == t.expect[k]);
  }
  // r0l starts at 0 in a program that branches; a program without branches leaves it alone.
  Compiled c;
  compile(c, std::string(kVertexHead) + "MOV OUT[0], IN[0]\n" + body + "END\n", gpu::ShaderBackendStage::Vertex);
  AgxDecoded d;
  CHECK(c.error == ShaderError::None && agx_decode(c.binary.code.view(), d) && d.op == AgxOp::Ldimm16);
  Compiled flat;
  compile(flat, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex);
  CHECK(flat.error == ShaderError::None && agx_decode(flat.binary.code.view(), d) && d.op == AgxOp::Ldimm32);
}

void test_fragment() {
  Compiled c;
  compile(c,
          "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[3], CONSTANT\nDCL IN[2], POSITION\nDCL IN[3], FACE\n"
          "DCL OUT[0], COLOR\nDCL OUT[1], COLOR[2]\nDCL OUT[2], POSITION\nDCL TEMP[0]\n"
          "MUL TEMP[0], IN[0].xyxy, IN[1].xxxx\nMOV OUT[0], TEMP[0]\nMOV OUT[1].xy, IN[2]\nMOV OUT[1].zw, IN[3].xxxx\n"
          "MOV OUT[2].z, IN[2].zzzz\nKILL_IF IN[0].xyxy\nEND\n",
          gpu::ShaderBackendStage::Fragment);
  CHECK(c.error == ShaderError::None);
  const uint32_t* t = c.target();
  const gpu::ShaderMetadata& md = c.binary.metadata;
  // W in 0, Z in 1, IN[0] x,y in 2..3, IN[1] x in 4.
  CHECK(t[kAgxTargetReadsZ] == 1 && t[kAgxTargetCoefficientRegisters] == 5);
  CHECK(md.inputs[0].location == 2 && md.inputs[1].location == 4 && md.inputs[1].flat && md.inputs[2].location == gpu::ShaderLink::kNoLocation);
  CHECK(((t[kAgxTargetInputComponents] >> 0) & 3) == 1 && ((t[kAgxTargetInputComponents] >> 2) & 3) == 0);
  CHECK(t[kAgxTargetColorRegisters] == 0x5 && md.color_outputs == 0x5 && t[kAgxTargetWritesDepth] == 1 && md.writes_depth);
  CHECK(t[kAgxTargetWritesSampleMask] == 1 && md.discards && t[kAgxTargetSystemValues] == 3);
  CHECK(t[kAgxTargetConstantBase] == kAgxFragmentUniformHalves && t[kAgxTargetUniformHalves] == kAgxFragmentUniformHalves);
  CHECK(md.outputs[1].location == 2 && md.outputs[2].location == gpu::ShaderLink::kNoLocation);

  auto run_fs = [&](float x, float y, bool back, Machine& m) {
    m.cf_value[0] = 0.5f;   // W
    m.cf_value[1] = 0.75f;  // Z
    m.cf_value[2] = x;
    m.cf_value[3] = y;
    m.cf_plane[4][0] = 100, m.cf_plane[4][1] = 200, m.cf_plane[4][2] = 3;
    m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridX)] = 10;
    m.sr[static_cast<uint32_t>(AgxSr::ThreadInGridY)] = 20;
    m.sr[static_cast<uint32_t>(AgxSr::Backfacing)] = back;
    return run(m, c.binary.code.view()) && !m.stopped;
  };
  Machine m;
  CHECK(run_fs(2.0f, 4.0f, true, m));
  CHECK(m.rf(4) == 6 && m.rf(5) == 12 && m.rf(6) == 6 && m.rf(7) == 12);
  CHECK(m.rf(12) == 10.5f && m.rf(13) == 20.5f && m.rf(14) == -1 && m.rf(15) == -1);
  CHECK(m.rf(kAgxDepthRegister) == 0.75f);
  CHECK(m.h[kAgxSampleMaskHalf] == 0xFF && m.h[0] == 0);
  Machine k;
  CHECK(run_fs(2.0f, -4.0f, false, k));
  CHECK(k.h[kAgxSampleMaskHalf] == 0 && k.rf(14) == 1 && k.h[0] == 0);
  // The smooth input is interpolated with iterproj through W, the flat one loaded with ldcf.
  uint32_t iterproj = 0, ldcf = 0;
  for (const AgxOp op : m.trace) {
    iterproj += op == AgxOp::Iterproj;
    ldcf += op == AgxOp::Ldcf;
  }
  CHECK(iterproj == 1 && ldcf == 1);

  // KILL, and COLOR[0] written to every target.
  Compiled all;
  gpu::ShaderOptions o;
  o.color_targets = 3;
  compile(all, "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.5, 0.25, 0.0 }\nMOV OUT[0], IMM[0]\nKILL\nEND\n",
          gpu::ShaderBackendStage::Fragment, o);
  CHECK(all.error == ShaderError::None && all.target()[kAgxTargetColorRegisters] == 0x7 && all.target()[kAgxTargetCoefficientRegisters] == 1);
  Machine am;
  CHECK(run(am, all.binary.code.view()));
  for (uint32_t i = 0; i < 3; ++i) CHECK(am.rf(4 + 4 * i) == 1.0f && am.rf(5 + 4 * i) == 0.5f && am.rf(7 + 4 * i) == 0.0f);
  CHECK(am.h[kAgxSampleMaskHalf] == 0);
}

void test_textures() {
  Compiled c;
  compile(c,
          "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\n"
          "DCL SAMP[0]\nDCL SAMP[2]\nDCL SAMP[3]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[2], 3D, FLOAT\nDCL SVIEW[3], CUBE, FLOAT\nDCL TEMP[0]\n"
          "TEX OUT[0], IN[0], SAMP[0], 2D\nTXB OUT[1].xz, IN[0].wzyx, SAMP[2], 3D\nTXL_SAT OUT[2], -IN[0], SAMP[3], CUBE\n"
          "MOV TEMP[0], IN[0]\nTEX TEMP[0], TEMP[0], SAMP[0], 2D\nMOV OUT[3], TEMP[0]\nEND\n",
          gpu::ShaderBackendStage::Fragment);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) printf("  %s line %u\n", c.binary.message, c.binary.line);
  CHECK(c.binary.metadata.samplers_used == 0xD && c.target()[kAgxTargetTextureStates] == 4 && c.target()[kAgxTargetSamplerStates] == 4);
  Machine m;
  m.cf_value[1] = 0.1f, m.cf_value[2] = 0.2f, m.cf_value[3] = 0.3f, m.cf_value[4] = 2.0f;
  m.texel[0] = 2.0f, m.texel[1] = -1.0f, m.texel[2] = 0.5f, m.texel[3] = 0.25f;
  CHECK(run(m, c.binary.code.view()));
  CHECK(m.samples.size() == 4);
  if (m.samples.size() == 4) {
    const Machine::Sample& a = m.samples[0];
    CHECK(a.dim == static_cast<uint32_t>(AgxDim::V2d) && a.ts == 0 && a.ss == 0 && a.lod_type == 0 && a.waited);
    CHECK(a.coord[0] == 0.1f && a.coord[1] == 0.2f);
    const Machine::Sample& b = m.samples[1];
    CHECK(b.dim == static_cast<uint32_t>(AgxDim::V3d) && b.ts == 2 && b.ss == 2 && b.lod_type == 5 && b.waited);
    CHECK(b.coord[0] == 2.0f && b.coord[1] == 0.3f && b.coord[2] == 0.2f && b.lod == half_bits(0.1f));
    const Machine::Sample& l = m.samples[2];
    CHECK(l.dim == static_cast<uint32_t>(AgxDim::Cube) && l.ts == 3 && l.lod_type == 6);
    CHECK(l.coord[0] == -0.1f && l.coord[1] == -0.2f && l.coord[2] == -0.3f && l.lod == half_bits(-2.0f));
  }
  CHECK(m.rf(4) == 2.0f && m.rf(5) == -1.0f && m.rf(6) == 0.5f && m.rf(7) == 0.25f);
  CHECK(m.rf(8) == 2.0f && m.rf(10) == 0.5f);
  CHECK(m.rf(12) == 1.0f && m.rf(13) == 0.0f && m.rf(14) == 0.5f && m.rf(15) == 0.25f);
  CHECK(m.rf(16) == 2.0f && m.rf(19) == 0.25f);
}

// Array textures: the layer rounded to nearest even, negative and NaN to 0, clamped to the layer count uniform - 1, an integer in the
// coordinate's last register; the layer counts after the constants.
void test_array_textures() {
  struct Case {
    const char* target;
    AgxDim dim;
    uint32_t coords;
  };
  const Case cases[] = {{"2D_ARRAY", AgxDim::V2dArray, 3}, {"1D_ARRAY", AgxDim::V1dArray, 2}, {"CUBE_ARRAY", AgxDim::CubeArray, 4}};
  for (const Case& k : cases) {
    Compiled c;
    compile(c,
            std::string("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[2]\nDCL SVIEW[0], 2D, FLOAT\n") +
                "DCL SVIEW[2], " + k.target + ", FLOAT\nDCL CONST[0..1]\nDCL TEMP[0]\nADD TEMP[0], IN[0], CONST[1]\n"
                "TEX TEMP[0], TEMP[0], SAMP[2], " + k.target + "\nTEX OUT[0], TEMP[0], SAMP[0], 2D\nEND\n",
            gpu::ShaderBackendStage::Fragment);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) {
      printf("  %s: %s line %u\n", k.target, c.binary.message, c.binary.line);
      continue;
    }
    const uint32_t base = c.target()[kAgxTargetLayerCountBase];
    CHECK(c.target()[kAgxTargetArraySamplers] == 0x4);
    CHECK(base == kAgxFragmentUniformHalves + 16 && c.target()[kAgxTargetUniformHalves] == base + 6);   // two constant rows, SAMP 0..2
    const float layers[] = {2.5f, 3.5f, -4.0f, 1.49f, 1000000.0f, NAN, 6.0f, 6.5f};
    const uint32_t want[] = {2, 4, 0, 1, 6, 0, 6, 6};   // with 7 layers
    for (uint32_t n = 0; n < 8; ++n) {
      Machine m;
      m.cf_value[0] = 1.0f;
      for (uint32_t i = 0; i < 4; ++i) m.cf_value[1 + i] = 0.0f;
      m.cf_value[k.coords] = layers[n];   // the last coordinate (coefficient 1 + coords - 1)
      m.u[base + 4] = 7;                   // SAMP[2]'s layer count
      m.u[base + 5] = 0;
      CHECK(run(m, c.binary.code.view()) && m.samples.size() == 2);
      if (m.samples.size() != 2) continue;
      const Machine::Sample& a = m.samples[0];
      CHECK(a.dim == static_cast<uint32_t>(k.dim) && a.ts == 2 && a.ss == 2 && a.waited);
      CHECK(a.raw[k.coords - 1] == want[n]);
      for (uint32_t i = 0; i + 1 < k.coords; ++i) CHECK(a.coord[i] == 0.0f);
      CHECK(m.samples[1].dim == static_cast<uint32_t>(AgxDim::V2d));
    }
    // A layer count of 1 clamps every layer to 0.
    Machine one;
    one.cf_value[0] = 1.0f;
    one.cf_value[k.coords] = 5.0f;
    one.u[base + 4] = 1;
    CHECK(run(one, c.binary.code.view()) && one.samples.size() == 2 && one.samples[0].raw[k.coords - 1] == 0);
  }
  // No array sampler: no layer counts.
  Compiled plain;
  compile(plain, "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n",
          gpu::ShaderBackendStage::Fragment);
  CHECK(plain.error == ShaderError::None && plain.target()[kAgxTargetLayerCountBase] == kAgxNoSlot && plain.target()[kAgxTargetArraySamplers] == 0);
}

void test_epilog_and_link() {
  // A fragment program writing colours 0 and 1, discarding and writing depth; the epilog for RGBA8 at 0 and RG16F at 4 bytes.
  Compiled f;
  compile(f,
          "FRAG\nDCL IN[0], GENERIC[1], PERSPECTIVE\nDCL IN[1], COLOR, CONSTANT\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], POSITION\n"
          "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1].yyyy\nMOV OUT[2].z, IN[0].xxxx\nKILL_IF IN[0]\nEND\n",
          gpu::ShaderBackendStage::Fragment);
  CHECK(f.error == ShaderError::None);
  AgxTilebufferLayout tib;
  tib.target_count = 2;
  tib.present[0] = tib.present[1] = true;
  tib.offset[0] = 0, tib.offset[1] = 4;
  tib.bytes[0] = 4, tib.bytes[1] = 4;
  tib.sample_size = 8;
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &f.binary.metadata;
  key.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Unorm, {}};
  key.targets[1] = {true, static_cast<uint8_t>(AgxRenderFormat::kF16), 2, 0xF, AgxTargetNumbers::Unorm, {}};
  ByteBuffer code(g_arena);
  CHECK(code.append(f.binary.code.view()));
  uint32_t halves = 0;
  const char* message = nullptr;
  CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::None);
  CHECK(halves % 8 == 0 && halves >= 2 * 12);
  Machine m;
  m.cf_value[0] = 1.0f;
  for (uint32_t k = 0; k < 4; ++k) m.cf_value[1 + k] = 0.1f * static_cast<float>(k + 1);
  m.cf_plane[5][2] = 0.5f, m.cf_plane[6][2] = 0.75f;
  CHECK(run(m, code.view()) && m.stopped);
  CHECK(m.zs.size() == 1 && m.zs[0].first == 0xFF && m.zs[0].second == fbits(0.1f));
  CHECK(m.sample_masks.size() == 1 && m.sample_masks[0].first == 0 && m.sample_masks[0].second == 0);   // nothing killed
  CHECK(m.pixwaits.size() == 2 && m.pixwaits[0] == 1 && m.pixwaits[1] == 0xC);
  CHECK(m.tiles.size() == 2);
  if (m.tiles.size() == 2) {
    CHECK(m.tiles[0].offset == 0 && m.tiles[0].format == static_cast<uint32_t>(AgxRenderFormat::kU8norm) && m.tiles[0].mask == 0xF);
    CHECK(bitsf(m.tiles[0].value[0]) == 0.1f && bitsf(m.tiles[0].value[3]) == 0.4f);
    CHECK(m.tiles[1].offset == 4 && m.tiles[1].format == static_cast<uint32_t>(AgxRenderFormat::kF16) && m.tiles[1].mask == 0x3);
    CHECK(bitsf(m.tiles[1].value[0]) == 0.75f);
  }
  // A killed pixel: every sample in the kill mask, the depth test still runs for none.
  Machine k;
  k.cf_value[1] = -1.0f;
  CHECK(run(k, code.view()) && k.sample_masks.size() == 1 && k.sample_masks[0].first == 0xFF && k.sample_masks[0].second == 0);

  // A write mask with a hole packs the channels.
  key.targets[0].write_mask = 0x5;
  ByteBuffer masked(g_arena);
  CHECK(masked.append(f.binary.code.view()) && agx_fragment_epilog(key, masked, &halves, &message) == ShaderError::None);
  Machine mm;
  for (uint32_t c = 0; c < 4; ++c) mm.cf_value[1 + c] = static_cast<float>(c + 1);
  CHECK(run(mm, masked.view()) && mm.tiles.size() == 2 && mm.tiles[0].mask == 0x5);
  if (mm.tiles.size() == 2) CHECK(bitsf(mm.tiles[0].value[0]) == 1.0f && bitsf(mm.tiles[0].value[1]) == 3.0f);
  // Refusals.
  // A partial mask on a format without per-channel masks is a read-modify-write (test_blending checks the values).
  key.targets[0].render_format = static_cast<uint8_t>(AgxRenderFormat::kRgb10a2);
  ByteBuffer rmw(g_arena);
  CHECK(agx_fragment_epilog(key, rmw, &halves, &message) == ShaderError::None && rmw.size() != 0);
  ByteBuffer refused(g_arena);
  // An 8-bit integer render format with non-integer numbers, or channels wider than it holds.
  key.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kI8), 4, 0xF, AgxTargetNumbers::Unorm, {}};
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);
  key.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kI8), 4, 0xF, AgxTargetNumbers::Integer, {}};
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);   // 32-bit channels
  key.targets[0].channel_bits[0] = key.targets[0].channel_bits[1] = key.targets[0].channel_bits[2] = key.targets[0].channel_bits[3] = 8;
  key.targets[0].channel_bits[2] = 0;
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);
  key.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Integer, {}};
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);
  key.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Unorm, {}};
  // A spilled target is written through the heap (AgxSpilledTargetTest runs it); a partial mask on it needs the texel-fetch sampler.
  tib.spilled[1] = true;
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::None);
  key.targets[1].write_mask = 0x1;
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);
  key.targets[1].write_mask = 0xF;
  tib.spilled[1] = false;
  tib.present[1] = false;
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);
  tib.present[1] = true;
  key.fragment = nullptr;
  CHECK(agx_fragment_epilog(key, refused, &halves, &message) == ShaderError::BadArgument);
  key.fragment = &f.binary.metadata;
  // Only a sample mask: one sample_mask with r1l.
  Compiled d;
  compile(d, "FRAG\nDCL OUT[0], COLOR\nKILL\nEND\n", gpu::ShaderBackendStage::Fragment);
  AgxEpilogKey dk;
  dk.layout = &tib;
  dk.fragment = &d.binary.metadata;
  dk.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Unorm, {}};
  ByteBuffer dcode(g_arena);
  CHECK(d.error == ShaderError::None && dcode.append(d.binary.code.view()) && agx_fragment_epilog(dk, dcode, &halves, &message) == ShaderError::None);
  Machine dm;
  CHECK(run(dm, dcode.view()) && dm.sample_masks.size() == 1 && dm.sample_masks[0].first == 0xFF && dm.sample_masks[0].second == 0 &&
        dm.zs.empty() && dm.tiles.empty());

  // Varying linkage: the vertex program's GENERIC[1] at slot 4 and COLOR at 8; the fragment program reads Z.
  Compiled v;
  compile(v,
          "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], COLOR\nDCL OUT[2], GENERIC[1]\nDCL OUT[3], PSIZE\n"
          "MOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nMOV OUT[2], IN[0]\nMOV OUT[3], IN[0]\nEND\n",
          gpu::ShaderBackendStage::Vertex);
  CHECK(v.error == ShaderError::None && v.target()[kAgxTargetVertexOutputs] == 13);
  Compiled z;
  compile(z,
          "FRAG\nDCL IN[0], GENERIC[1], PERSPECTIVE\nDCL IN[1], COLOR, CONSTANT\nDCL IN[2], POSITION\nDCL OUT[0], COLOR\n"
          "ADD OUT[0], IN[0].xyzx, IN[1].yyyy\nMOV OUT[0].w, IN[2].zzzz\nEND\n",
          gpu::ShaderBackendStage::Fragment);
  CHECK(z.error == ShaderError::None);
  AgxVaryingLink link;
  CHECK(agx_link_varyings(v.binary.metadata, z.binary.metadata, agx_provoking_vertex(false, false), &link) == Status::Ok);
  CHECK(link.slots32 == 2 + 8 && link.coefficient_registers == 2 + 3 + 2 && link.binding_count == 4);
  CHECK(link.bindings[0].source == cs::CoefficientSource::kVarying && link.bindings[0].base_slot == 0 && link.bindings[0].base_register == 0 &&
        link.bindings[0].shade == cs::ShadeModel::kLinear);
  CHECK(link.bindings[1].source == cs::CoefficientSource::kFragcoordZ && link.bindings[1].base_slot == 1 && link.bindings[1].base_register == 1);
  CHECK(link.bindings[2].components == 3 && link.bindings[2].base_slot == 2 + 4 && link.bindings[2].base_register == 2 &&
        link.bindings[2].shade == cs::ShadeModel::kPerspective);
  CHECK(link.bindings[3].components == 2 && link.bindings[3].base_slot == 2 && link.bindings[3].base_register == 5 &&
        link.bindings[3].shade == cs::ShadeModel::kFlatVertex0);
  CHECK(agx_link_varyings(v.binary.metadata, z.binary.metadata, agx_provoking_vertex(true, false), &link) == Status::Ok && link.bindings[3].shade == cs::ShadeModel::kFlatVertex2);
  CHECK(agx_link_varyings(v.binary.metadata, z.binary.metadata, agx_provoking_vertex(true, true), &link) == Status::Ok && link.bindings[3].shade == cs::ShadeModel::kFlatVertex2);
  // A triangle fan with the first vertex provoking: vertex 1 of each triangle (vertex 0 is the centre).
  CHECK(agx_link_varyings(v.binary.metadata, z.binary.metadata, agx_provoking_vertex(false, true), &link) == Status::Ok && link.bindings[3].shade == cs::ShadeModel::kFlatVertex1);
  CHECK(link.bindings[2].shade == cs::ShadeModel::kPerspective);
  uint8_t table[4 + 4 * kAgxMaxCoefficientBindings];
  uint32_t bytes = 0;
  CHECK(agx_write_cf_bindings(link.slots32, link.coefficient_registers, ArrayView<const AgxCoefficientBinding>(link.bindings, link.binding_count),
                              ByteView(table, sizeof(table)), &bytes) == Status::Ok &&
        bytes == 4 + 4 * 4);
  CHECK(agx_link_varyings(v.binary.metadata, z.binary.metadata, 3, &link) == Status::Invalid);   // no vertex 3
  // Refusals: an input the vertex program does not write, swapped stages.
  Compiled g;
  compile(g, "FRAG\nDCL IN[0], GENERIC[7], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Fragment);
  CHECK(g.error == ShaderError::None && agx_link_varyings(v.binary.metadata, g.binary.metadata, 0, &link) == Status::Invalid);
  CHECK(agx_link_varyings(z.binary.metadata, v.binary.metadata, 0, &link) == Status::Invalid);
}

void test_refusals() {
  auto error_of = [](const std::string& text, gpu::ShaderBackendStage stage, gpu::ShaderOptions o = {}) {
    Compiled c;
    const AgxShaderBackend backend(g_arena);
    gpu::ShaderSource source;
    source.stage = stage;
    source.text = StringView(text.c_str());
    c.error = backend.compile(source, o, c.binary);
    return c.error;
  };
  const AgxShaderBackend backend(g_arena);
  CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment) &&
        !backend.supports(gpu::ShaderBackendStage::Compute) && !backend.supports(gpu::ShaderBackendStage::Geometry));
  CHECK(strcmp(backend.name(), "Apple AGX G13/G14") == 0);
  gpu::ShaderOptions piece;
  piece.standalone = false;
  const std::string vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
  CHECK(error_of(vs, gpu::ShaderBackendStage::Compute) == ShaderError::BadArgument);
  CHECK(error_of(vs, gpu::ShaderBackendStage::Fragment, piece) == ShaderError::BadArgument);   // the text is a vertex program
  CHECK(error_of("", gpu::ShaderBackendStage::Vertex) == ShaderError::BadArgument);
  CHECK(error_of("VERT\nFOO OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::Parse);
  // A standalone fragment program has no epilog.
  CHECK(error_of("FRAG\nDCL OUT[0], COLOR\nEND\n", gpu::ShaderBackendStage::Fragment) == ShaderError::Unsupported);
  CHECK(error_of("FRAG\nDCL OUT[0], COLOR\nEND\n", gpu::ShaderBackendStage::Fragment, piece) == ShaderError::None);
  CHECK(error_of("FRAG\nDCL OUT[0], GENERIC[0]\nEND\n", gpu::ShaderBackendStage::Fragment, piece) == ShaderError::Unsupported);
  CHECK(error_of("FRAG\nDCL OUT[0], COLOR[8]\nEND\n", gpu::ShaderBackendStage::Fragment, piece) == ShaderError::Unsupported);
  CHECK(error_of("FRAG\nDCL IN[0], INSTANCEID\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Fragment, piece) ==
        ShaderError::Unsupported);
  CHECK(error_of("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\nTXB OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n",
                 gpu::ShaderBackendStage::Fragment, piece) == ShaderError::Unsupported);
  CHECK(error_of("VERT\nDCL OUT[0], POSITION\nKILL\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::Unsupported);
  CHECK(error_of("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nUADD_SAT OUT[0], IN[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex) != ShaderError::None);
  CHECK(error_of("VERT\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::Unsupported);
  // Constants past the uniform registers: 16 attributes take 6 * 16 + 5 halves, 64 rows of constants another 512.
  CHECK(error_of("VERT\nDCL CONST[0..63]\nDCL OUT[0], POSITION\nMOV OUT[0], CONST[63]\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::TooLarge);
  CHECK(error_of("VERT\nDCL CONST[0..59]\nDCL OUT[0], POSITION\nMOV OUT[0], CONST[59]\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::None);
  // More live values than registers: 40 temporaries of four components live at once.
  std::string many = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..40]\n";
  for (int i = 0; i < 40; ++i) many += "MOV TEMP[" + std::to_string(i) + "], IN[0]\n";
  for (int i = 0; i < 40; ++i) many += "ADD TEMP[40], TEMP[40], TEMP[" + std::to_string(i) + "]\n";
  many += "MOV OUT[0], TEMP[40]\nEND\n";
  CHECK(error_of(many, gpu::ShaderBackendStage::Vertex) == ShaderError::TooLarge);
  // The same number of temporaries one after another fits: each register is reused once its value is dead.
  std::string serial = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..40]\n";
  for (int i = 0; i < 40; ++i) serial += "MOV TEMP[" + std::to_string(i) + "], IN[0]\nADD TEMP[40], TEMP[40], TEMP[" + std::to_string(i) + "]\n";
  serial += "MOV OUT[0], TEMP[40]\nEND\n";
  Compiled sc;
  compile(sc, serial, gpu::ShaderBackendStage::Vertex);
  CHECK(sc.error == ShaderError::None && sc.target()[kAgxTargetGeneralHalves] <= 2 * 64);
  Machine sm;
  sm.setf(8, 1.0f);
  CHECK(run(sm, sc.binary.code.view()) && bitsf(sm.slots[0]) == 40.0f);
  // Code size limit.
  gpu::ShaderOptions small;
  small.max_code_bytes = 16;
  CHECK(error_of(vs, gpu::ShaderBackendStage::Vertex, small) == ShaderError::TooLarge);
  // Out of memory at every allocation.
  for (uint32_t n = 0; n < 12; ++n) {
    g_arena.fail_after(n);
    const ShaderError e = error_of(vs, gpu::ShaderBackendStage::Vertex);
    g_arena.clear_failures();
    CHECK(e == ShaderError::OutOfMemory || e == ShaderError::None || e == ShaderError::Parse);   // the parser reports its own failures
  }
  // IF without ENDIF and stray ENDIF (the parser may refuse them first).
  CHECK(error_of("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::Parse);
  CHECK(error_of("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nENDIF\nEND\n", gpu::ShaderBackendStage::Vertex) == ShaderError::Parse);
}


bool blend_reads_dst_for_test(const AgxBlend& b) {
  auto reads = [](AgxBlendFactor f) {
    return f == AgxBlendFactor::DstColor || f == AgxBlendFactor::OneMinusDstColor || f == AgxBlendFactor::DstAlpha ||
           f == AgxBlendFactor::OneMinusDstAlpha || f == AgxBlendFactor::SrcAlphaSaturate;
  };
  auto minmax = [](AgxBlendOp op) { return op == AgxBlendOp::Min || op == AgxBlendOp::Max; };
  return minmax(b.rgb_op) || minmax(b.alpha_op) || b.rgb_dst != AgxBlendFactor::Zero || b.alpha_dst != AgxBlendFactor::Zero ||
         reads(b.rgb_src) || reads(b.alpha_src);
}

// ------------------------------------------------------------------------------------------------------------------------- blending

float clamp_numbers(float v, AgxTargetNumbers n) {
  if (n == AgxTargetNumbers::Unorm) return v != v ? 0.0f : v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
  if (n == AgxTargetNumbers::Snorm) return v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
  return v;
}

float blend_factor(AgxBlendFactor f, uint32_t c, const float* s, const float* d, const float* k, float da) {
  const float dc = c == 3 ? da : d[c];
  switch (f) {
    case AgxBlendFactor::Zero: return 0.0f;
    case AgxBlendFactor::One: return 1.0f;
    case AgxBlendFactor::SrcColor: return s[c];
    case AgxBlendFactor::OneMinusSrcColor: return 1.0f - s[c];
    case AgxBlendFactor::DstColor: return dc;
    case AgxBlendFactor::OneMinusDstColor: return 1.0f - dc;
    case AgxBlendFactor::SrcAlpha: return s[3];
    case AgxBlendFactor::OneMinusSrcAlpha: return 1.0f - s[3];
    case AgxBlendFactor::DstAlpha: return da;
    case AgxBlendFactor::OneMinusDstAlpha: return 1.0f - da;
    case AgxBlendFactor::ConstantColor: return k[c];
    case AgxBlendFactor::OneMinusConstantColor: return 1.0f - k[c];
    case AgxBlendFactor::ConstantAlpha: return k[3];
    case AgxBlendFactor::OneMinusConstantAlpha: return 1.0f - k[3];
    case AgxBlendFactor::SrcAlphaSaturate: return c == 3 ? 1.0f : (s[3] < 1.0f - da ? s[3] : 1.0f - da);
  }
  return 0.0f;
}

// The GL/Vulkan blend of one component.
float blend_reference(const AgxBlend& b, uint32_t c, const float* s, const float* d, const float* k, float da) {
  const AgxBlendOp op = c == 3 ? b.alpha_op : b.rgb_op;
  const float sv = s[c], dv = c == 3 ? d[3] : d[c];
  if (op == AgxBlendOp::Min) return sv < dv ? sv : dv;
  if (op == AgxBlendOp::Max) return sv > dv ? sv : dv;
  const float st = sv * blend_factor(c == 3 ? b.alpha_src : b.rgb_src, c, s, d, k, da);
  const float dt = dv * blend_factor(c == 3 ? b.alpha_dst : b.rgb_dst, c, s, d, k, da);
  return op == AgxBlendOp::Add ? st + dt : op == AgxBlendOp::Subtract ? st - dt : dt - st;
}

struct BlendRun {
  std::vector<Machine::Tile> stores, loads;
  bool ok = false;
};

void run_blend(BlendRun& r, const Compiled& f, const AgxTilebufferLayout& tib, const AgxEpilogTarget& target, const float (&src)[4],
               const float (&dst)[4][4], const float (&constant)[4]) {
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &f.binary.metadata;
  key.targets[0] = target;
  ByteBuffer code(g_arena);
  uint32_t halves = 0;
  const char* message = nullptr;
  if (!code.append(f.binary.code.view()) || agx_fragment_epilog(key, code, &halves, &message) != ShaderError::None) {
    printf("  epilog: %s\n", message ? message : "append");
    return;
  }
  Machine m;
  m.cf_value[0] = 1.0f;
  for (uint32_t k = 0; k < 4; ++k) m.cf_value[1 + k] = src[k];
  for (uint32_t s = 0; s < 4; ++s)
    for (uint32_t k = 0; k < 4; ++k) m.tile_dst[s][k] = fbits(dst[s][k]);
  for (uint32_t k = 0; k < 4; ++k) {
    m.u[4 + 2 * k] = static_cast<uint16_t>(fbits(constant[k]));
    m.u[5 + 2 * k] = static_cast<uint16_t>(fbits(constant[k]) >> 16);
  }
  r.ok = run(m, code.view()) && m.stopped && halves <= 256 && halves % 8 == 0;
  r.stores = m.tiles;
  r.loads = m.tile_loads;
}

void test_blending() {
  Compiled f;
  compile(f, "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Fragment);
  CHECK(f.error == ShaderError::None);
  AgxTilebufferLayout tib;
  tib.target_count = 1;
  tib.present[0] = true;
  tib.offset[0] = 8;
  tib.bytes[0] = 8;
  tib.sample_size = 16;
  const float src[4] = {0.75f, 1.5f, -0.25f, 0.6f};       // outside [0, 1] on purpose: fixed-point targets clamp it
  const float dst[4][4] = {{0.5f, 0.25f, 1.0f, 0.4f}, {0.1f, 0.2f, 0.3f, 0.9f}, {0.0f, 1.0f, 0.5f, 0.0f}, {0.9f, 0.8f, 0.7f, 0.6f}};
  const float constant[4] = {0.2f, -0.5f, 2.0f, 0.3f};
  static constexpr AgxTargetNumbers kNumbers[] = {AgxTargetNumbers::Unorm, AgxTargetNumbers::Snorm, AgxTargetNumbers::Float};
  uint32_t cases = 0;
  // Every factor pair for the colour, every operation, the three number classes, with and without destination alpha.
  for (AgxTargetNumbers numbers : kNumbers) {
    for (uint32_t components : {4u, 3u}) {
      for (uint32_t op = 0; op < kAgxBlendOpCount; ++op) {
        for (uint32_t sf = 0; sf < kAgxBlendFactorCount; ++sf) {
          for (uint32_t df = 0; df < kAgxBlendFactorCount; ++df) {
            if (op >= 3 && (sf != 0 || df != 0)) continue;   // min and max ignore the factors: once is enough
            AgxEpilogTarget t{true, static_cast<uint8_t>(AgxRenderFormat::kF16), static_cast<uint8_t>(components), 0xF, numbers, {}};
            t.blend.enabled = true;
            t.blend.rgb_op = static_cast<AgxBlendOp>(op);
            t.blend.rgb_src = static_cast<AgxBlendFactor>(sf);
            t.blend.rgb_dst = static_cast<AgxBlendFactor>(df);
            t.blend.alpha_op = static_cast<AgxBlendOp>((op + sf) % kAgxBlendOpCount);
            t.blend.alpha_src = static_cast<AgxBlendFactor>(df);
            t.blend.alpha_dst = static_cast<AgxBlendFactor>(sf);
            BlendRun r;
            run_blend(r, f, tib, t, src, dst, constant);
            ++cases;
            float s[4], k[4];
            for (uint32_t c = 0; c < 4; ++c) s[c] = clamp_numbers(src[c], numbers), k[c] = clamp_numbers(constant[c], numbers);
            const float da = components == 4 ? dst[0][3] : 1.0f;
            bool ok = r.ok && r.stores.size() == 1 && r.stores[0].mask == (1u << components) - 1 && r.stores[0].samples == 0xFF &&
                      r.stores[0].offset == 8;
            const bool reads = blend_reads_dst_for_test(t.blend);
            ok = ok && r.loads.size() == (reads ? 1u : 0u);
            if (reads && r.loads.size() == 1) ok = ok && r.loads[0].mask == (1u << components) - 1 && r.loads[0].offset == 8;
            for (uint32_t c = 0; ok && c < components; ++c) {
              const float want = blend_reference(t.blend, c, s, dst[0], k, da);
              const float got = bitsf(r.stores[0].value[c]);
              if (!near(got, want, 1e-6f)) {
                printf("  blend numbers %u components %u op %u factors %u/%u component %u: got %g want %g\n", static_cast<uint32_t>(numbers),
                       components, op, sf, df, c, got, want);
                ok = false;
              }
            }
            CHECK(ok);
          }
        }
      }
    }
  }
  CHECK(cases > 1000);

  // Integer targets are not blended: the colour is stored as it is, nothing is read.
  {
    AgxEpilogTarget t{true, static_cast<uint8_t>(AgxRenderFormat::kI32), 4, 0xF, AgxTargetNumbers::Integer, {}};
    t.blend.enabled = true;
    t.blend.rgb_dst = AgxBlendFactor::One;
    BlendRun r;
    run_blend(r, f, tib, t, src, dst, constant);
    CHECK(r.ok && r.loads.empty() && r.stores.size() == 1 && bitsf(r.stores[0].value[1]) == 1.5f);
  }
  // Integer targets narrower than 32 bits: every channel clamped to its range before st_tile (unsigned and signed, 8, 16, 10 and 2 bits).
  {
    struct Case {
      const char* imm;
      uint8_t rf;
      bool sign;
      uint8_t bits[4];
      uint8_t mask;
      uint32_t want[4];
    };
    const Case cases[] = {
        {"300.0, 200.0, -1.0, 5.0", static_cast<uint8_t>(AgxRenderFormat::kI8), false, {8, 8, 8, 8}, 0xF, {255, 200, 255, 5}},
        {"70000.0, -70000.0, -5.0, 2147483000.0", static_cast<uint8_t>(AgxRenderFormat::kI16), true, {16, 16, 16, 16}, 0xF,
         {32767, 0xFFFF8000u, 0xFFFFFFFBu, 32767}},
        {"2000.0, 1023.0, 0.0, 7.0", static_cast<uint8_t>(AgxRenderFormat::kI16), false, {10, 10, 10, 2}, 0xF, {1023, 1023, 0, 3}},
        {"-200.0, 127.0, -128.0, 128.0", static_cast<uint8_t>(AgxRenderFormat::kI8), true, {8, 8, 8, 8}, 0xF,
         {0xFFFFFF80u, 127, 0xFFFFFF80u, 127}},
        // A 32-bit channel is not clamped; masked channels are not touched (the store's mask leaves them out).
        {"300.0, 9.0, 4.0, 3.0", static_cast<uint8_t>(AgxRenderFormat::kI32), false, {32, 8, 32, 32}, 0x3, {300, 9, 0, 0}},
    };
    for (const Case& k : cases) {
      Compiled g;
      compile(g, std::string("FRAG\nDCL OUT[0], COLOR\nDCL TEMP[0]\nIMM[0] FLT32 { ") + k.imm + " }\nF2I TEMP[0], IMM[0]\nMOV OUT[0], TEMP[0]\nEND\n",
              gpu::ShaderBackendStage::Fragment);
      CHECK(g.error == ShaderError::None);
      AgxEpilogKey key;
      key.layout = &tib;
      key.fragment = &g.binary.metadata;
      key.targets[0] = {true, k.rf, 4, k.mask, AgxTargetNumbers::Integer, {}};
      key.targets[0].integer_signed = k.sign;
      for (uint32_t c = 0; c < 4; ++c) key.targets[0].channel_bits[c] = k.bits[c];
      ByteBuffer code(g_arena);
      uint32_t halves = 0;
      const char* message = nullptr;
      CHECK(code.append(g.binary.code.view()) && agx_fragment_epilog(key, code, &halves, &message) == ShaderError::None);
      Machine m;
      CHECK(run(m, code.view()) && m.stopped && m.tiles.size() == 1 && m.tile_loads.empty() && halves % 8 == 0);
      if (m.tiles.size() == 1) {
        CHECK(m.tiles[0].format == k.rf && m.tiles[0].mask == k.mask);
        uint32_t n = 0;
        for (uint32_t c = 0; c < 4; ++c) {
          if (!((k.mask >> c) & 1)) continue;
          CHECK(m.tiles[0].value[n] == k.want[c]);
          ++n;
        }
      }
    }
  }
  // Four samples: read, blend and write each sample on its own.
  {
    AgxTilebufferLayout ms = tib;
    ms.samples = 4;
    AgxEpilogTarget t{true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Unorm, {}};
    t.blend.enabled = true;
    t.blend.rgb_src = t.blend.alpha_src = AgxBlendFactor::SrcAlpha;
    t.blend.rgb_dst = t.blend.alpha_dst = AgxBlendFactor::OneMinusSrcAlpha;
    BlendRun r;
    run_blend(r, f, ms, t, src, dst, constant);
    CHECK(r.ok && r.loads.size() == 4 && r.stores.size() == 4);
    for (uint32_t s = 0; s < 4 && r.stores.size() == 4 && r.loads.size() == 4; ++s) {
      CHECK(r.loads[s].samples == (1u << s) && r.stores[s].samples == (1u << s));
      const float want = 0.75f * 0.6f + dst[s][0] * 0.4f;
      CHECK(near(bitsf(r.stores[s].value[0]), want, 1e-6f));
    }
    // A target that does not read the tilebuffer stores all samples at once.
    t.blend.rgb_dst = t.blend.alpha_dst = AgxBlendFactor::Zero;
    t.blend.rgb_src = t.blend.alpha_src = AgxBlendFactor::ConstantColor;
    BlendRun c;
    run_blend(c, f, ms, t, src, dst, constant);
    CHECK(c.ok && c.loads.empty() && c.stores.size() == 1 && c.stores[0].samples == 0xFF);
    if (c.stores.size() == 1) CHECK(near(bitsf(c.stores[0].value[0]), 0.75f * 0.2f) && bitsf(c.stores[0].value[1]) == 0.0f);
  }
  // A partial write mask on RGB10A2 (no per-channel masks): the whole pixel is read, the masked channels kept, all four written.
  {
    AgxEpilogTarget t{true, static_cast<uint8_t>(AgxRenderFormat::kRgb10a2), 4, 0x5, AgxTargetNumbers::Unorm, {}};
    BlendRun r;
    run_blend(r, f, tib, t, src, dst, constant);
    CHECK(r.ok && r.loads.size() == 1 && r.stores.size() == 1);
    if (r.stores.size() == 1) {
      CHECK(r.stores[0].mask == 0xF && bitsf(r.stores[0].value[0]) == 0.75f && bitsf(r.stores[0].value[1]) == 0.25f &&
            bitsf(r.stores[0].value[2]) == -0.25f && bitsf(r.stores[0].value[3]) == 0.4f);
    }
    // The same with blending: the written channels blended, the others kept.
    t.blend.enabled = true;
    t.blend.rgb_dst = t.blend.alpha_dst = AgxBlendFactor::One;
    BlendRun b;
    run_blend(b, f, tib, t, src, dst, constant);
    CHECK(b.ok && b.loads.size() == 1 && b.stores.size() == 1);
    if (b.stores.size() == 1) {
      CHECK(near(bitsf(b.stores[0].value[0]), 0.75f + 0.5f) && bitsf(b.stores[0].value[1]) == 0.25f &&
            near(bitsf(b.stores[0].value[2]), 0.0f + 1.0f) && bitsf(b.stores[0].value[3]) == 0.4f);
    }
  }
  // A blended target with a hole in its write mask on a format with masks: packed store of the blended channels.
  {
    AgxEpilogTarget t{true, static_cast<uint8_t>(AgxRenderFormat::kF16), 4, 0xA, AgxTargetNumbers::Float, {}};
    t.blend.enabled = true;
    t.blend.rgb_op = t.blend.alpha_op = AgxBlendOp::Max;
    BlendRun r;
    run_blend(r, f, tib, t, src, dst, constant);
    CHECK(r.ok && r.loads.size() == 1 && r.stores.size() == 1);
    if (r.stores.size() == 1) CHECK(r.stores[0].mask == 0xA && bitsf(r.stores[0].value[0]) == 1.5f && bitsf(r.stores[0].value[1]) == 0.6f);
  }
  // Refusals: factors and operations outside the lists, a sample count the tilebuffer cannot have.
  {
    AgxEpilogKey key;
    key.layout = &tib;
    key.fragment = &f.binary.metadata;
    key.targets[0] = {true, static_cast<uint8_t>(AgxRenderFormat::kF16), 4, 0xF, AgxTargetNumbers::Float, {}};
    key.targets[0].blend.enabled = true;
    key.targets[0].blend.rgb_src = static_cast<AgxBlendFactor>(kAgxBlendFactorCount);
    ByteBuffer code(g_arena);
    uint32_t halves = 0;
    const char* message = nullptr;
    CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::BadArgument && code.size() == 0);
    key.targets[0].blend.rgb_src = AgxBlendFactor::One;
    key.targets[0].blend.alpha_op = static_cast<AgxBlendOp>(kAgxBlendOpCount);
    CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::BadArgument && code.size() == 0);
    key.targets[0].blend.alpha_op = AgxBlendOp::Add;
    key.targets[0].numbers = static_cast<AgxTargetNumbers>(9);
    CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::BadArgument && code.size() == 0);
    key.targets[0].numbers = AgxTargetNumbers::Float;
    AgxTilebufferLayout three = tib;
    three.samples = 3;
    key.layout = &three;
    CHECK(agx_fragment_epilog(key, code, &halves, &message) == ShaderError::BadArgument && code.size() == 0);
    // Out of memory at every allocation of a blending epilog.
    key.layout = &tib;
    key.targets[0].blend.rgb_dst = AgxBlendFactor::OneMinusConstantAlpha;
    bool saw = false;
    for (uint32_t n = 0; n < 12; ++n) {
      ByteBuffer c(g_arena);
      g_arena.fail_after(n);
      const ShaderError e = agx_fragment_epilog(key, c, &halves, &message);
      g_arena.clear_failures();
      CHECK(e == ShaderError::OutOfMemory || e == ShaderError::None);
      saw |= e == ShaderError::OutOfMemory;
    }
    CHECK(saw);
  }
}

// Mutated program text: every result is a defined error or a program the model runs.
void test_mutations() {
  const std::string base =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0..1]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
      "IMM[0] FLT32 { 1.0, 0.5, 0.25, 0.0 }\nMUL TEMP[0], IN[0], IMM[0]\nIF TEMP[0].xxxx\nTEX TEMP[1], TEMP[0], SAMP[0], 2D\nELSE\n"
      "MOV TEMP[1], IMM[0].wzyx\nENDIF\nMAD OUT[0], TEMP[1], TEMP[0], IN[0]\nKILL_IF TEMP[1]\nEND\n";
  uint32_t seed = 12345;
  uint32_t compiled = 0;
  for (uint32_t i = 0; i < 400; ++i) {
    std::string text = base;
    seed = seed * 1103515245u + 12345u;
    const uint32_t at = (seed >> 8) % text.size();
    seed = seed * 1103515245u + 12345u;
    text[at] = static_cast<char>("0123456789[]., XYZWxyzw-|_\n"[(seed >> 8) % 27]);
    Compiled c;
    compile(c, text, gpu::ShaderBackendStage::Fragment);
    if (c.error == ShaderError::None) {
      ++compiled;
      Machine m;
      CHECK(run(m, c.binary.code.view()));
    } else {
      CHECK(c.binary.message != nullptr);
    }
  }
  CHECK(compiled > 0);
}

}  // namespace

int main() {
  test_vertex_convention();
  test_float_arithmetic();
  test_sine_sequence();
  test_integer_arithmetic();
  test_control_flow();
  test_fragment();
  test_textures();
  test_array_textures();
  test_epilog_and_link();
  test_blending();
  test_refusals();
  test_mutations();
  if (g_failed) {
    printf("AgxShaderBackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxShaderBackendTest: all passed\n");
  return 0;
}
