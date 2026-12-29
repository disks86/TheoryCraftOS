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

// The AGX vertex prolog (Agx.md 11.9): prologs generated for every attribute format, decoded with the G5a decoder and run on a
// one-thread model of the instructions they use, with a memory holding the vertex buffers. The model is deliberately unkind where the
// documents leave a detail open: an 8-bit load leaves garbage in the upper half of each 16-bit register, a 16-bit source of a 32-bit
// integer operation is sign-extended, a register written by a load reads as poison until the `wait`, and more than 8 outstanding loads
// fail. Checked: every format (types, 8/16/32-bit components, 1 to 4 components, the packed 10:10:10:2 formats, half floats) against a
// host conversion, the defaults of missing components, the convention's uniforms (base addresses, clamps, base instance) for several
// attribute counts, per-vertex and per-instance elements with divisors (the division compared with the host's for edge values), the
// clamp, 64-bit addresses, 16 attributes with the load limit, a prolog in front of a compiled vertex program, every refusal and out of
// memory at every allocation.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxVertexProlog.hpp"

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
float half_to_float(uint16_t bits) {
  _Float16 h;
  memcpy(&h, &bits, 2);
  return static_cast<float>(h);
}
uint16_t float_to_half(float f) {
  const _Float16 h = static_cast<_Float16>(f);
  uint16_t b;
  memcpy(&b, &h, 2);
  return b;
}

// ------------------------------------------------------------------------------------------------------------- the instruction model

constexpr uint64_t kMemoryBase = 0x1FFFF0000ull;   // the buffers straddle the 4 GiB line, so the address must be computed in 64 bits

struct Machine {
  uint16_t h[256] = {};
  bool pending[256] = {};
  uint16_t u[512] = {};
  std::vector<uint8_t> memory;
  std::vector<uint64_t> load_addresses;
  uint32_t slots[200] = {};
  int last_slot = -1;
  int outstanding = 0;
  bool stopped = false;
  bool bad = false;
  const char* why = "";

  void fail(const char* reason) {
    if (!bad) why = reason;
    bad = true;
  }
  uint32_t r(uint32_t reg) const { return h[2 * reg] | static_cast<uint32_t>(h[2 * reg + 1]) << 16; }
  void set(uint32_t reg, uint32_t v) {
    h[2 * reg] = static_cast<uint16_t>(v);
    h[2 * reg + 1] = static_cast<uint16_t>(v >> 16);
  }
  void touch(uint32_t half, uint32_t halves) {
    for (uint32_t k = 0; k < halves; ++k)
      if (half + k >= 256 || pending[half + k]) fail("a loaded register read before its wait");
  }
  // An integer source widened to 32 or 64 bits: 16-bit registers sign-extended (the unkind choice).
  uint64_t rd(const AgxOperand& o) {
    switch (o.kind) {
      case AgxValueKind::Reg:
        touch(o.value, o.size / 16);
        if (o.size == 16) return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(h[o.value])));
        if (o.size == 32) return h[o.value] | static_cast<uint32_t>(h[o.value + 1]) << 16;
        return (h[o.value] | static_cast<uint64_t>(h[o.value + 1]) << 16) | (static_cast<uint64_t>(h[o.value + 2]) << 32) |
               (static_cast<uint64_t>(h[o.value + 3]) << 48);
      case AgxValueKind::Uniform:
        if (o.size == 16) return u[o.value];
        return u[o.value] | static_cast<uint32_t>(u[o.value + 1]) << 16;
      case AgxValueKind::Imm:
        return o.value;
      default:
        fail("an operand kind the model does not have");
        return 0;
    }
  }
  uint32_t rd32(const AgxOperand& o) { return static_cast<uint32_t>(rd(o)); }
  float fl(const AgxOperand& o) {
    float f;
    if (o.kind == AgxValueKind::Reg && o.size == 16) {
      touch(o.value, 1);
      f = half_to_float(h[o.value]);
    } else {
      f = bitsf(rd32(o));
    }
    if (o.abs) f = fabsf(f);
    if (o.neg) f = -f;
    return f;
  }
  void wr(const AgxOperand& o, uint64_t v) {
    if (o.kind != AgxValueKind::Reg || o.value + o.size / 16 > 256) {
      fail("a destination that is not a register");
      return;
    }
    for (uint32_t k = 0; k < o.size / 16u; ++k) {
      h[o.value + k] = static_cast<uint16_t>(v >> (16 * k));
      pending[o.value + k] = false;
    }
  }
};

bool fcond(uint32_t cond, float a, float b) {
  bool v;
  switch (cond & 7) {
    case 0: v = a == b; break;
    case 1: v = a < b; break;
    case 2: v = a > b; break;
    case 5: v = a >= b; break;
    case 6: v = a <= b; break;
    default: v = false; break;
  }
  return (cond & 8) ? !v : v;
}
bool icond(uint32_t cond, uint32_t a, uint32_t b) {
  bool v;
  switch (cond & 7) {
    case 0: v = a == b; break;
    case 1: v = a < b; break;
    case 2: v = a > b; break;
    default: v = false; break;
  }
  return (cond & 8) ? !v : v;
}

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
    pc += d.length;
    switch (d.op) {
      case AgxOp::Stop: m.stopped = true; return !m.bad;
      case AgxOp::Trap: return false;
      case AgxOp::Ldimm16: case AgxOp::Ldimm32: m.wr(ops[0], fv(AgxField::Imm)); break;
      case AgxOp::Mov: m.wr(ops[0], m.rd(ops[1])); break;
      case AgxOp::And: m.wr(ops[0], m.rd(ops[1]) & m.rd(ops[2])); break;
      case AgxOp::Iadd: case AgxOp::Isub: {
        // A 32-bit source of a 64-bit operation is zero-extended unless it carries sx.
        auto ext = [&](const AgxOperand& o) {
          const uint64_t v = m.rd(o);
          if (ops[0].size == 64 && o.size == 32) return o.sx ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))) : v & 0xFFFFFFFFu;
          return v;
        };
        const uint64_t a = ext(ops[1]), b = ext(ops[2]);
        m.wr(ops[0], d.op == AgxOp::Iadd ? a + b : a - b);
        break;
      }
      case AgxOp::Imul: {
        const uint64_t a = m.rd32(ops[1]), b = m.rd32(ops[2]);
        m.wr(ops[0], a * b);
        break;
      }
      case AgxOp::Shl: m.wr(ops[0], m.rd32(ops[1]) << (m.rd32(ops[2]) & 31)); break;
      case AgxOp::Shr: m.wr(ops[0], m.rd32(ops[1]) >> (m.rd32(ops[2]) & 31)); break;
      case AgxOp::Asr: m.wr(ops[0], static_cast<uint32_t>(static_cast<int32_t>(m.rd32(ops[1])) >> (m.rd32(ops[2]) & 31))); break;
      case AgxOp::Icsel: {
        const bool c = icond(fv(AgxField::Condition), m.rd32(ops[1]), m.rd32(ops[2]));
        const uint32_t x = m.rd32(ops[3]), y = m.rd32(ops[4]);
        m.wr(ops[0], c ? x : y);
        break;
      }
      case AgxOp::Fcsel: {
        const bool c = fcond(fv(AgxField::Condition), m.fl(ops[1]), m.fl(ops[2]));
        const uint32_t x = m.rd32(ops[3]), y = m.rd32(ops[4]);
        m.wr(ops[0], c ? x : y);
        break;
      }
      case AgxOp::Fadd: m.wr(ops[0], ops[0].size == 16 ? float_to_half(m.fl(ops[1]) + m.fl(ops[2])) : fbits(m.fl(ops[1]) + m.fl(ops[2]))); break;
      case AgxOp::Fmul: m.wr(ops[0], fbits(m.fl(ops[1]) * m.fl(ops[2]))); break;
      case AgxOp::U32ToF: m.wr(ops[0], fbits(static_cast<float>(m.rd32(ops[1])))); break;
      case AgxOp::S32ToF: m.wr(ops[0], fbits(static_cast<float>(static_cast<int32_t>(m.rd32(ops[1]))))); break;
      case AgxOp::Load: {
        const uint32_t format = fv(AgxField::Format), mask = fv(AgxField::Mask);
        if (fv(AgxField::Shift) != 0 || ops[2].kind != AgxValueKind::Imm || ops[2].value != 0 || ops[1].size != 64 || mask == 0 ||
            (mask & (mask + 1)) != 0 || ops[0].mask != mask) {
          m.fail("a load the prolog should not emit");
          break;
        }
        const uint64_t address = m.rd(ops[1]);
        m.load_addresses.push_back(address);
        const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
        const uint32_t bytes = format == static_cast<uint32_t>(AgxFormat::I8) ? 1 : format == static_cast<uint32_t>(AgxFormat::I16) ? 2 : 4;
        if (format > 2 || (bytes == 4) != (ops[0].size == 32) || address % bytes != 0) {
          m.fail("a load format, size or alignment the prolog should not emit");
          break;
        }
        const uint32_t halves = bytes == 4 ? 2 : 1;
        for (uint32_t c = 0; c < count; ++c) {
          uint32_t v = 0;
          const uint64_t at = address + c * bytes;
          if (at >= kMemoryBase && at - kMemoryBase + bytes <= m.memory.size()) memcpy(&v, &m.memory[at - kMemoryBase], bytes);
          else v = 0xDEADBEEF;   // outside every buffer: never read by a correct prolog unless the test expects it
          if (bytes == 1) v |= 0xA500;   // garbage above the byte
          const uint32_t half = ops[0].value + c * halves;
          for (uint32_t k = 0; k < halves; ++k) {
            if (half + k >= 256) {
              m.fail("a load past the register file");
              break;
            }
            m.h[half + k] = static_cast<uint16_t>(v >> (16 * k));
            m.pending[half + k] = true;
          }
        }
        if (++m.outstanding > 8) m.fail("more than 8 loads outstanding");
        break;
      }
      case AgxOp::Wait:
        for (bool& p : m.pending) p = false;
        m.outstanding = 0;
        break;
      case AgxOp::StVar: {
        const uint32_t slot = ops[1].value;
        if (slot >= 200) {
          m.fail("a slot past the model");
          break;
        }
        m.slots[slot] = m.rd32(ops[0]);
        if (fv(AgxField::Last)) m.last_slot = static_cast<int>(slot);
        break;
      }
      default:
        printf("  model: no %s\n", info.mnemonic);
        return false;
    }
  }
  return !m.bad;
}

// ------------------------------------------------------------------------------------------------------------------------- the reference

uint32_t reference_element(const AgxVertexAttribute& a, uint32_t vertex, uint32_t instance, uint32_t base_instance, uint32_t clamp) {
  uint32_t e = !a.per_instance ? vertex : a.divisor == 0 ? base_instance : instance / a.divisor + base_instance;
  return e > clamp ? clamp : e;
}

// The value of component c (as the 32-bit register the main program reads) of `raw` (the element's bytes).
uint32_t reference_component(const AgxVertexAttribute& a, const uint8_t* raw, uint32_t c) {
  const bool float_like = a.type != AgxAttributeType::Uint && a.type != AgxAttributeType::Sint;
  if (c >= a.components) return c == 3 ? (float_like ? fbits(1.0f) : 1u) : 0u;
  uint32_t bits = a.bits;
  uint64_t value;
  if (a.bits == 10) {
    uint32_t w;
    memcpy(&w, raw, 4);
    bits = c == 3 ? 2 : 10;
    value = (w >> (10 * c)) & ((1u << bits) - 1);
  } else {
    uint32_t v = 0;
    memcpy(&v, raw + c * (a.bits / 8), a.bits / 8);
    value = v;
  }
  const bool sign = a.type == AgxAttributeType::Snorm || a.type == AgxAttributeType::Sscaled || a.type == AgxAttributeType::Sint;
  int64_t s = static_cast<int64_t>(value);
  if (sign && bits < 64 && (value >> (bits - 1)) & 1) s -= static_cast<int64_t>(1ull << bits);
  switch (a.type) {
    case AgxAttributeType::Float: return a.bits == 16 ? fbits(half_to_float(static_cast<uint16_t>(value))) : static_cast<uint32_t>(value);
    case AgxAttributeType::Uint: case AgxAttributeType::Sint: return static_cast<uint32_t>(s);
    case AgxAttributeType::Uscaled: return fbits(static_cast<float>(value));
    case AgxAttributeType::Sscaled: return fbits(static_cast<float>(s));
    case AgxAttributeType::Unorm: return fbits(static_cast<float>(static_cast<double>(value) / static_cast<double>((1ull << bits) - 1)));
    case AgxAttributeType::Snorm: {
      const double v = static_cast<double>(s) / static_cast<double>((1ull << (bits - 1)) - 1);
      return fbits(static_cast<float>(v < -1.0 ? -1.0 : v));
    }
  }
  return 0;
}

bool same_value(const AgxVertexAttribute& a, uint32_t got, uint32_t want) {
  if (got == want) return true;
  if (a.type != AgxAttributeType::Unorm && a.type != AgxAttributeType::Snorm) return false;
  // Normalised values are a product with the rounded reciprocal: within 2 ulp of the exact quotient, and exact at 0 and +-1.
  const float g = bitsf(got), w = bitsf(want);
  if (w == 0.0f || w == 1.0f || w == -1.0f) return g == w;
  return fabsf(g - w) <= 2.5e-7f * fabsf(w);
}

struct Setup {
  AgxVertexPrologKey key;
  uint64_t base[kAgxMaxAttributes] = {};
  uint32_t clamp[kAgxMaxAttributes] = {};
  uint32_t base_instance = 0;
};

void load_uniforms(Machine& m, const Setup& s) {
  const uint32_t n = s.key.attribute_count;
  for (uint32_t a = 0; a < n; ++a) {
    for (uint32_t k = 0; k < 4; ++k) m.u[4 * a + k] = static_cast<uint16_t>(s.base[a] >> (16 * k));
    m.u[4 * n + 2 * a] = static_cast<uint16_t>(s.clamp[a]);
    m.u[4 * n + 2 * a + 1] = static_cast<uint16_t>(s.clamp[a] >> 16);
  }
  m.u[6 * n] = 0x1234;   // base vertex: not used by the fetch
  m.u[6 * n + 2] = static_cast<uint16_t>(s.base_instance);
  m.u[6 * n + 3] = static_cast<uint16_t>(s.base_instance >> 16);
  m.u[6 * n + 4] = 7;    // draw id
}

struct Prolog {
  ByteBuffer code{g_arena};
  uint32_t halves = 0;
  ShaderError error = ShaderError::None;
  const char* message = "";
};

ShaderError build(Prolog& p, const AgxVertexPrologKey& key, bool end = true) {
  p.error = agx_vertex_prolog(key, p.code, &p.halves, &p.message);
  if (p.error == ShaderError::None && end) {
    AgxProgramWriter w(p.code);
    (void)w.end();
    if (!w.ok()) p.error = ShaderError::OutOfMemory;
  }
  return p.error;
}

// Runs the prolog for one vertex and checks every attribute register against the reference.
bool run_and_compare(const Setup& s, const std::vector<uint8_t>& memory, uint32_t vertex, uint32_t instance) {
  Prolog p;
  if (build(p, s.key) != ShaderError::None) {
    printf("  build: %s: %s\n", gpu::shader_error_name(p.error), p.message);
    return false;
  }
  Machine m;
  m.memory = memory;
  load_uniforms(m, s);
  m.set(5, vertex);
  m.set(6, instance);
  m.set(1, 0xCAFEF00D);
  if (!run(m, p.code.view()) || !m.stopped) {
    printf("  run failed: %s\n", m.why);
    return false;
  }
  bool ok = m.r(5) == vertex && m.r(6) == instance && m.r(1) == 0xCAFEF00D && m.h[0] == 0;
  const uint32_t n = s.key.attribute_count;
  for (uint32_t a = 0; a < n; ++a) {
    const AgxVertexAttribute& at = s.key.attributes[a];
    uint8_t raw[16] = {};
    if (at.enabled) {
      const uint32_t e = reference_element(at, vertex, instance, s.base_instance, s.clamp[a]);
      const uint64_t address = s.base[a] + static_cast<uint64_t>(e) * at.stride;
      const uint32_t bytes = agx_vertex_attribute_bytes(at);
      if (address < kMemoryBase || address - kMemoryBase + bytes > memory.size()) {
        printf("  test setup reads outside memory\n");
        return false;
      }
      memcpy(raw, &memory[address - kMemoryBase], bytes);
    }
    AgxVertexAttribute shown = at;
    if (!at.enabled) shown.components = 0;
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t want = reference_component(shown, raw, c), got = m.r(8 + 4 * a + c);
      if (!same_value(shown, got, want)) {
        printf("  attribute %u (type %u, %u bits, %u components) component %u: got %08x want %08x (vertex %u instance %u)\n", a,
               static_cast<uint32_t>(at.type), at.bits, at.components, c, got, want, vertex, instance);
        ok = false;
      }
    }
  }
  return ok;
}

std::vector<uint8_t> random_memory(uint32_t bytes, uint32_t seed) {
  std::vector<uint8_t> memory(bytes);
  for (uint8_t& b : memory) {
    seed = seed * 1103515245u + 12345u;
    b = static_cast<uint8_t>(seed >> 16);
  }
  return memory;
}

// ------------------------------------------------------------------------------------------------------------------------------ tests

void test_formats() {
  std::vector<uint8_t> memory = random_memory(4096, 99);
  // Fixed values where the conversions have edges: 0, all ones, the most negative, half-float specials.
  const uint8_t edges[] = {0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x80, 0x7F, 0xFF, 0xFF, 0x7F,
                           0x00, 0x3C, 0x00, 0xBC, 0x00, 0x7C, 0x01, 0x00, 0x00, 0x80, 0xFF, 0x7B, 0x01, 0x80, 0x00, 0xC0};
  memcpy(&memory[0], edges, sizeof(edges));
  static constexpr AgxAttributeType kTypes[] = {AgxAttributeType::Float, AgxAttributeType::Unorm, AgxAttributeType::Snorm,
                                                AgxAttributeType::Uscaled, AgxAttributeType::Sscaled, AgxAttributeType::Uint,
                                                AgxAttributeType::Sint};
  uint32_t formats = 0;
  for (AgxAttributeType type : kTypes) {
    for (uint32_t bits : {8u, 16u, 32u, 10u}) {
      for (uint32_t components = 1; components <= 4; ++components) {
        AgxVertexAttribute at;
        at.enabled = true;
        at.type = type;
        at.bits = static_cast<uint8_t>(bits);
        at.components = static_cast<uint8_t>(components);
        const uint32_t bytes = agx_vertex_attribute_bytes(at);
        if (bytes == 0) continue;
        ++formats;
        at.stride = bytes <= 4 ? 4 : 16;
        // The attribute under test is attribute 1 of 3, so that the uniform offsets depend on n.
        Setup s;
        s.key.attribute_count = 3;
        s.key.attributes[1] = at;
        s.key.attributes[0].enabled = true;
        s.key.attributes[0].type = AgxAttributeType::Uint;
        s.key.attributes[0].components = 1;
        s.key.attributes[0].stride = 4;
        s.base[0] = kMemoryBase + 2048;
        s.clamp[0] = 100;
        s.base[1] = kMemoryBase;
        s.clamp[1] = 1000 / at.stride;
        for (uint32_t vertex : {0u, 1u, 2u, 3u, 5u, 17u, 40u}) CHECK(run_and_compare(s, memory, vertex, 0));
      }
    }
  }
  CHECK(formats == 6 * 4 + 7 * 4 + 7 * 4 + 6);   // 8 bits: no float; 16 and 32 bits: every type; packed: six types
}

void test_defaults_and_disabled() {
  std::vector<uint8_t> memory = random_memory(1024, 5);
  Setup s;
  s.key.attribute_count = 4;
  // Attribute 0 disabled (0, 0, 0, 1.0), attribute 2 two integer components (z 0, w integer 1), attribute 3 one float.
  s.key.attributes[2] = {true, AgxAttributeType::Sint, 16, 2, false, 1, 4};
  s.key.attributes[3] = {true, AgxAttributeType::Float, 32, 1, false, 1, 8};
  s.base[2] = s.base[3] = kMemoryBase + 16;
  s.clamp[2] = s.clamp[3] = 50;
  CHECK(run_and_compare(s, memory, 9, 0));
}

void test_instancing_and_division() {
  // The element is observed through the load address: stride 1 byte per element would be misaligned, so 4.
  static constexpr uint32_t kDivisors[] = {0, 1, 2, 3, 5, 6, 7, 10, 64, 100, 641, 1000, 65535, 65537, 0x7FFFFFFF, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF};
  static constexpr uint32_t kInstances[] = {0, 1, 2, 3, 6, 7, 99, 641, 65536, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF, 123456789};
  for (uint32_t d : kDivisors) {
    Setup s;
    s.key.attribute_count = 1;
    s.key.attributes[0] = {true, AgxAttributeType::Uint, 32, 1, true, d, 4};
    s.base[0] = 0x100000000ull;
    s.clamp[0] = 0xFFFFFFFF;
    s.base_instance = 3;
    Prolog p;
    CHECK(build(p, s.key) == ShaderError::None);
    for (uint32_t instance : kInstances) {
      Machine m;
      load_uniforms(m, s);
      m.set(6, instance);
      m.set(5, 77);
      CHECK(run(m, p.code.view()) && m.load_addresses.size() == 1);
      const uint64_t want = s.base[0] + 4ull * ((d == 0 ? 0 : instance / d) + 3u);
      if (m.load_addresses.empty() || m.load_addresses[0] != want) {
        printf("  divisor %u instance %u: address %llx want %llx\n", d, instance,
               m.load_addresses.empty() ? 0ull : static_cast<unsigned long long>(m.load_addresses[0]), static_cast<unsigned long long>(want));
        ++g_failed;
      }
    }
  }
  // Pseudo-random divisors and instances against the host division.
  uint32_t seed = 7;
  for (uint32_t i = 0; i < 300; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const uint32_t d = (seed >> (seed & 15)) | 1u;
    Setup s;
    s.key.attribute_count = 1;
    s.key.attributes[0] = {true, AgxAttributeType::Uint, 32, 1, true, d, 4};
    s.clamp[0] = 0xFFFFFFFF;
    Prolog p;
    CHECK(build(p, s.key) == ShaderError::None);
    for (uint32_t k = 0; k < 8; ++k) {
      seed = seed * 1664525u + 1013904223u;
      Machine m;
      load_uniforms(m, s);
      m.set(6, seed);
      CHECK(run(m, p.code.view()) && m.load_addresses.size() == 1 && m.load_addresses[0] == 4ull * (seed / d));
    }
  }
  // Per-instance values read from memory with a base instance, beside a per-vertex attribute.
  std::vector<uint8_t> memory = random_memory(2048, 11);
  Setup s;
  s.key.attribute_count = 2;
  s.key.attributes[0] = {true, AgxAttributeType::Unorm, 8, 4, false, 1, 4};
  s.key.attributes[1] = {true, AgxAttributeType::Float, 32, 3, true, 3, 12};
  s.base[0] = kMemoryBase;
  s.base[1] = kMemoryBase + 512;
  s.clamp[0] = 100;
  s.clamp[1] = 100;
  s.base_instance = 2;
  for (uint32_t instance : {0u, 1u, 2u, 3u, 8u, 30u}) CHECK(run_and_compare(s, memory, instance + 4, instance));
}

void test_clamp_and_addresses() {
  std::vector<uint8_t> memory = random_memory(0x20000, 3);
  Setup s;
  s.key.attribute_count = 1;
  s.key.attributes[0] = {true, AgxAttributeType::Uint, 32, 4, false, 1, 16};
  s.base[0] = kMemoryBase + 0x100;
  s.clamp[0] = 9;
  // Elements 0..9 read themselves, everything past 9 reads element 9 (no access beyond the buffer).
  for (uint32_t vertex : {0u, 8u, 9u, 10u, 1000u, 0xFFFFFFFFu}) CHECK(run_and_compare(s, memory, vertex, 0));
  // Addresses across the 4 GiB line (kMemoryBase + 0x10000 is 0x2_0000_0000) and a stride above the 8-bit immediate.
  s.key.attributes[0].stride = 0x1000;
  s.base[0] = kMemoryBase + 0x8000;
  s.clamp[0] = 20;
  for (uint32_t vertex : {0u, 7u, 8u, 9u, 20u, 21u}) CHECK(run_and_compare(s, memory, vertex, 0));
  // A stride of 0: every vertex reads element 0.
  s.key.attributes[0].stride = 0;
  for (uint32_t vertex : {0u, 5u, 0xFFFFFFFFu}) CHECK(run_and_compare(s, memory, vertex, 0));
}

void test_sixteen_attributes() {
  std::vector<uint8_t> memory = random_memory(8192, 21);
  Setup s;
  s.key.attribute_count = kAgxMaxAttributes;
  static constexpr AgxAttributeType kTypes[] = {AgxAttributeType::Float, AgxAttributeType::Snorm, AgxAttributeType::Uint, AgxAttributeType::Sscaled};
  for (uint32_t a = 0; a < kAgxMaxAttributes; ++a) {
    AgxVertexAttribute& at = s.key.attributes[a];
    at.enabled = a != 5;
    at.type = kTypes[a % 4];
    at.bits = a % 3 == 0 ? 32 : 16;
    at.components = static_cast<uint8_t>(1 + a % 4);
    at.per_instance = a % 5 == 4;
    at.divisor = a % 7;
    at.stride = 16;
    s.base[a] = kMemoryBase + 256 * a;
    s.clamp[a] = 12;
  }
  s.base_instance = 1;
  for (uint32_t vertex : {0u, 3u, 11u, 15u}) CHECK(run_and_compare(s, memory, vertex, vertex * 2));
  Prolog p;
  CHECK(build(p, s.key) == ShaderError::None);
  // Registers r8..r71 hold the attributes, the scratch block follows; all of it inside the 256 halves.
  CHECK(p.halves == (2 * (8 + 64 + 8) + 7) / 8 * 8 && p.halves <= 256);
  // No attributes: nothing to fetch.
  Setup none;
  Prolog q;
  CHECK(build(q, none.key, false) == ShaderError::None && q.code.size() == 0);
}

// The prolog in front of a vertex program compiled by the backend: what the program stores is the converted attribute.
void test_with_main_program() {
  const AgxShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  const char* text =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\n"
      "ADD TEMP[0], IN[0], IN[1]\nMOV OUT[0], IN[0]\nMOV OUT[1], TEMP[0]\nEND\n";
  source.text = StringView(text);
  gpu::ShaderBinary main{g_arena};
  CHECK(backend.compile(source, gpu::ShaderOptions{}, main) == ShaderError::None);
  const uint32_t n = main.metadata.target[kAgxTargetAttributeCount];
  CHECK(n == 2);
  Setup s;
  s.key.attribute_count = n;
  s.key.attributes[0] = {true, AgxAttributeType::Float, 32, 3, false, 1, 12};
  s.key.attributes[1] = {true, AgxAttributeType::Unorm, 8, 4, false, 1, 4};
  std::vector<uint8_t> memory(256);
  const float position[3] = {0.5f, -2.0f, 3.25f};
  memcpy(&memory[12], position, sizeof(position));   // vertex 1
  const uint8_t color[4] = {0, 255, 51, 102};
  memcpy(&memory[128 + 4], color, 4);                // vertex 1
  s.base[0] = kMemoryBase;
  s.base[1] = kMemoryBase + 128;
  s.clamp[0] = s.clamp[1] = 3;
  Prolog p;
  CHECK(build(p, s.key, false) == ShaderError::None);
  CHECK(p.code.append(main.code.view()));
  Machine m;
  m.memory = memory;
  load_uniforms(m, s);
  m.set(5, 1);
  CHECK(run(m, p.code.view()) && m.stopped && m.last_slot == 7);
  CHECK(bitsf(m.slots[0]) == 0.5f && bitsf(m.slots[1]) == -2.0f && bitsf(m.slots[2]) == 3.25f && bitsf(m.slots[3]) == 1.0f);
  CHECK(bitsf(m.slots[4]) == 0.5f && bitsf(m.slots[5]) == -1.0f && fabsf(bitsf(m.slots[6]) - 3.45f) < 1e-6f && fabsf(bitsf(m.slots[7]) - 1.4f) < 1e-6f);
  // The convention block is exactly what the prolog reads.
  CHECK(main.metadata.target[kAgxTargetConstantBase] >= agx_vertex_prolog_uniform_halves(n));
}

void test_refusals() {
  Prolog p;
  AgxVertexPrologKey key;
  key.attribute_count = kAgxMaxAttributes + 1;
  CHECK(build(p, key) == ShaderError::BadArgument);
  struct Bad {
    AgxAttributeType type;
    uint8_t bits, components;
    uint32_t stride;
  };
  static constexpr Bad kBad[] = {
      {AgxAttributeType::Float, 8, 4, 4},    {AgxAttributeType::Float, 10, 4, 4}, {AgxAttributeType::Unorm, 10, 3, 4},
      {AgxAttributeType::Uint, 12, 1, 4},    {AgxAttributeType::Uint, 0, 1, 4},   {AgxAttributeType::Uint, 32, 0, 4},
      {AgxAttributeType::Uint, 32, 5, 20},   {AgxAttributeType::Uint, 32, 1, 6},  {AgxAttributeType::Sint, 16, 1, 3},
      {AgxAttributeType::Unorm, 10, 4, 2},   {AgxAttributeType::Float, 16, 2, 1},
  };
  for (const Bad& b : kBad) {
    Prolog q;
    AgxVertexPrologKey k;
    k.attribute_count = 2;
    k.attributes[1] = {true, b.type, b.bits, b.components, false, 1, b.stride};
    CHECK(build(q, k) == ShaderError::BadArgument && q.message[0] != 0 && q.code.size() == 0);
  }
  // A refused attribute that is disabled does not matter.
  Prolog d;
  AgxVertexPrologKey k;
  k.attribute_count = 1;
  k.attributes[0] = {false, AgxAttributeType::Float, 8, 9, false, 1, 3};
  CHECK(build(d, k) == ShaderError::None);
  // Out of memory at every allocation of the code buffer.
  AgxVertexPrologKey big;
  big.attribute_count = 8;
  for (uint32_t a = 0; a < 8; ++a) big.attributes[a] = {true, AgxAttributeType::Snorm, 16, 4, true, 3, 8};
  bool saw_oom = false;
  for (uint32_t n = 0; n < 16; ++n) {
    Prolog q;
    g_arena.fail_after(n);
    const ShaderError e = agx_vertex_prolog(big, q.code, &q.halves, &q.message);
    g_arena.clear_failures();
    CHECK(e == ShaderError::OutOfMemory || e == ShaderError::None);
    saw_oom |= e == ShaderError::OutOfMemory;
  }
  CHECK(saw_oom);
}

}  // namespace

int main() {
  test_formats();
  test_defaults_and_disabled();
  test_instancing_and_division();
  test_clamp_and_addresses();
  test_sixteen_attributes();
  test_with_main_program();
  test_refusals();
  if (g_failed) {
    printf("AgxVertexPrologTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxVertexPrologTest: all passed\n");
  return 0;
}
