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

// The TGSI vertex compiler of R300-R500 (AMD/R300/AmdR300ShaderBackend) against docs/Hardware/AMD/R300.md 11.8: every float operation
// of the parsed form compiled, uploaded into the PVS model (tests/FakeAmdR300Pvs.hpp) and run against the TGSI meaning computed on the
// host, on an R300, an R420 and an R520 (the sine polynomial of the R300 group and the sine opcode of the others); the read-port
// legalisation, the macro MAD, the output numbering and VAP_OUTPUT_VTX_FMT words, the constant image (CONST, immediates, internal
// rows), IF / ELSE / ENDIF by predication, the metadata, and every refusal.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Pvs.hpp"
#include "FakeAmdR300Stream.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300ShaderBackend.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kR420 = 0x4A48, kRs690 = 0x791E, kR520 = 0x7100, kRv515 = 0x7140;

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }
using Vec = R300PvsModel::Vec;
Vec v4(float x, float y, float z, float w) {
  Vec v;
  v.v[0] = x, v.v[1] = y, v.v[2] = z, v.v[3] = w;
  return v;
}

struct Compiled {
  DmaArena arena;
  gpu::ShaderBinary binary{arena};
  ShaderError error = ShaderError::None;
};

void compile(Compiled& c, const std::string& text, uint16_t id) {
  const AmdR300ShaderBackend backend(c.arena, chip(id));
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text.c_str());
  c.error = backend.compile(source, gpu::ShaderOptions{}, c.binary);
}

// Uploads a compiled program (as a device would: code, control words, the constant image with CONST taken from `consts`) into the
// PVS model and runs one vertex.
std::vector<Vec> execute(Compiled& c, uint16_t id, const std::vector<Vec>& inputs, const std::vector<Vec>& consts, uint32_t outputs,
                         bool* ok) {
  const AmdR300Chip ch = chip(id);
  const gpu::ShaderMetadata& m = c.binary.metadata;
  DmaArena arena;
  List<uint32_t> list(arena);
  AmdR300CommandWriter w(list);
  w.reg(pvs_reg::kStateFlush, 0);
  w.reg(pvs_reg::kCodeCntl0, m.target[kTargetCodeCntl0]);
  w.reg(pvs_reg::kCodeCntl1, m.target[kTargetCodeCntl1]);
  w.reg(pvs_reg::kVectorIndex, 0);
  const uint32_t words = static_cast<uint32_t>(c.binary.code.size() / 4);
  w.word(packet::type0_one_reg(pvs_reg::kUploadData, words));
  const ConstByteView code = c.binary.code.view();
  for (uint32_t k = 0; k < words; ++k)
    w.word(code[4 * k] | code[4 * k + 1] << 8 | code[4 * k + 2] << 16 | static_cast<uint32_t>(code[4 * k + 3]) << 24);
  w.reg(pvs_reg::kVapCntl, m.target[kTargetVapCntl]);
  std::vector<uint32_t> image;
  for (uint64_t k = 0; k < c.binary.uniforms.count(); ++k) {
    const gpu::ShaderUniform& u = c.binary.uniforms[k];
    image.push_back(u.kind == gpu::ShaderUniform::Kind::Constant ? fb(consts[u.index].v[u.component]) : u.bits);
  }
  if (!image.empty()) CHECK(append_pvs_constants(w, ch, 0, ArrayView<const uint32_t>(image.data(), image.size())) == PvsStatus::Ok);
  CHECK(w.ok());
  std::vector<uint32_t> stream;
  for (uint64_t k = 0; k < list.count(); ++k) stream.push_back(list[k]);
  R300PvsModel model(ch.r500_group());
  model.apply(R300Stream::parse(stream));
  std::vector<Vec> in = inputs;
  in.resize(16);
  std::vector<Vec> out = model.run(in, outputs);
  *ok = model.ok;
  return out;
}

bool near(float a, float b, float tolerance = 1e-5f) {
  if (isnan(a) || isnan(b)) return isnan(a) && isnan(b);
  if (isinf(a) || isinf(b)) return a == b;
  return fabsf(a - b) <= tolerance * (1.0f + fabsf(b));
}

const Vec kA = v4(0.3f, -1.7f, 2.5f, -0.5f), kB = v4(1.5f, 0.25f, -2.0f, 4.0f), kC = v4(-0.75f, 3.0f, 0.5f, 1.25f);

// "OP OUT[1], IN[0], IN[1], IN[2]" (as many sources as given) after "MOV OUT[0], IN[0]", against `ref`.
void check_op(uint16_t id, const char* op, uint32_t sources, const std::function<Vec(const Vec&, const Vec&, const Vec&)>& ref,
              float tolerance = 1e-5f, const char* srcs = nullptr) {
  std::string text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..1]\n";
  text += "0: MOV OUT[0], IN[0]\n1: ";
  text += op;
  text += " OUT[1]";
  if (srcs) {
    text += srcs;
  } else {
    for (uint32_t k = 0; k < sources; ++k) text += k == 0 ? ", IN[0]" : k == 1 ? ", IN[1]" : ", IN[2]";
  }
  text += "\n2: END\n";
  Compiled c;
  compile(c, text, id);
  if (c.error != ShaderError::None) {
    printf("FAILED %s on %04x: %s (%s)\n", op, id, gpu::shader_error_name(c.error), c.binary.message);
    ++g_failed;
    return;
  }
  bool ok = false;
  const std::vector<Vec> out = execute(c, id, {kA, kB, kC}, {}, 2, &ok);
  const Vec want = ref(kA, kB, kC);
  bool same = ok;
  for (int k = 0; k < 4; ++k) same &= near(out[1].v[k], want.v[k], tolerance);
  for (int k = 0; k < 4; ++k) same &= near(out[0].v[k], kA.v[k]);
  if (!same) {
    printf("FAILED %s on %04x: got (%g %g %g %g) want (%g %g %g %g)%s\n", op, id, out[1].v[0], out[1].v[1], out[1].v[2], out[1].v[3],
           want.v[0], want.v[1], want.v[2], want.v[3], ok ? "" : " (model error)");
    ++g_failed;
  }
}

Vec each(const Vec& a, const std::function<float(float)>& f) { return v4(f(a.v[0]), f(a.v[1]), f(a.v[2]), f(a.v[3])); }
Vec each2(const Vec& a, const Vec& b, const std::function<float(float, float)>& f) {
  return v4(f(a.v[0], b.v[0]), f(a.v[1], b.v[1]), f(a.v[2], b.v[2]), f(a.v[3], b.v[3]));
}
Vec splat(float x) { return v4(x, x, x, x); }

void test_operations(uint16_t id) {
  using V = const Vec&;
  check_op(id, "MOV", 1, [](V a, V, V) { return a; });
  check_op(id, "ADD", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x + y; }); });
  check_op(id, "SUB", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x - y; }); });
  check_op(id, "MUL", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x * y; }); });
  check_op(id, "MAD", 3, [](V a, V b, V c) { return v4(a.v[0] * b.v[0] + c.v[0], a.v[1] * b.v[1] + c.v[1], a.v[2] * b.v[2] + c.v[2], a.v[3] * b.v[3] + c.v[3]); });
  check_op(id, "MAX", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x > y ? x : y; }); });
  check_op(id, "MIN", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x < y ? x : y; }); });
  check_op(id, "SGE", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x >= y ? 1.0f : 0.0f; }); });
  check_op(id, "SLT", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x < y ? 1.0f : 0.0f; }); });
  check_op(id, "SGT", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x > y ? 1.0f : 0.0f; }); });
  check_op(id, "SLE", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x <= y ? 1.0f : 0.0f; }); });
  check_op(id, "SEQ", 2, [](V, V, V) { return v4(1, 0, 0, 1); }, 1e-5f, ", IN[0].xyzw, IN[0].xzyw");
  check_op(id, "SNE", 2, [](V, V, V) { return v4(0, 1, 1, 0); }, 1e-5f, ", IN[0].xyzw, IN[0].xzyw");
  check_op(id, "DP4", 2, [](V a, V b, V) { return splat(a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2] + a.v[3] * b.v[3]); });
  check_op(id, "DP3", 2, [](V a, V b, V) { return splat(a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2]); });
  check_op(id, "DP2", 2, [](V a, V b, V) { return splat(a.v[0] * b.v[0] + a.v[1] * b.v[1]); });
  check_op(id, "FRC", 1, [](V a, V, V) { return each(a, [](float x) { return x - floorf(x); }); });
  check_op(id, "FLR", 1, [](V a, V, V) { return each(a, floorf); });
  check_op(id, "CEIL", 1, [](V a, V, V) { return each(a, ceilf); });
  check_op(id, "TRUNC", 1, [](V a, V, V) { return each(a, truncf); });
  check_op(id, "ROUND", 1, [](V a, V, V) { return each(a, [](float x) { return floorf(x + 0.5f); }); });
  check_op(id, "ABS", 1, [](V a, V, V) { return each(a, fabsf); });
  check_op(id, "NEG", 1, [](V a, V, V) { return each(a, [](float x) { return -x; }); });
  check_op(id, "MOV", 1, [](V a, V, V) { return each(a, [](float x) { return -fabsf(x); }); }, 1e-5f, ", -|IN[0]|");
  check_op(id, "SSG", 1, [](V a, V, V) { return each(a, [](float x) { return x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; }); });
  check_op(id, "LRP", 3, [](V a, V b, V c) { return v4(a.v[0] * b.v[0] + (1 - a.v[0]) * c.v[0], a.v[1] * b.v[1] + (1 - a.v[1]) * c.v[1],
                                                        a.v[2] * b.v[2] + (1 - a.v[2]) * c.v[2], a.v[3] * b.v[3] + (1 - a.v[3]) * c.v[3]); }, 1e-5f);
  check_op(id, "XPD", 2, [](V a, V b, V) { return v4(a.v[1] * b.v[2] - a.v[2] * b.v[1], a.v[2] * b.v[0] - a.v[0] * b.v[2],
                                                      a.v[0] * b.v[1] - a.v[1] * b.v[0], 1.0f); });
  check_op(id, "CMP", 3, [](V a, V b, V c) { return v4(a.v[0] < 0 ? b.v[0] : c.v[0], a.v[1] < 0 ? b.v[1] : c.v[1], a.v[2] < 0 ? b.v[2] : c.v[2],
                                                        a.v[3] < 0 ? b.v[3] : c.v[3]); });
  check_op(id, "DIV", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x / y; }); });
  check_op(id, "RCP", 1, [](V a, V, V) { return splat(1.0f / a.v[0]); });
  check_op(id, "RSQ", 1, [](V, V b, V) { return splat(1.0f / sqrtf(0.25f)); }, 1e-5f, ", IN[1].yyyy");
  check_op(id, "RSQ", 1, [](V a, V, V) { return splat(1.0f / sqrtf(1.7f)); }, 1e-5f, ", IN[0].yyyy");   // |x|
  check_op(id, "SQRT", 1, [](V, V b, V) { return splat(sqrtf(b.v[0])); }, 1e-5f, ", IN[1]");
  check_op(id, "EX2", 1, [](V a, V, V) { return splat(exp2f(a.v[0])); });
  check_op(id, "LG2", 1, [](V, V b, V) { return splat(log2f(b.v[0])); }, 1e-5f, ", IN[1]");
  check_op(id, "POW", 2, [](V a, V b, V) { return splat(powf(a.v[0], b.v[0])); }, 1e-5f);
  check_op(id, "MOV_SAT", 1, [](V a, V, V) { return each(a, [](float x) { return x < 0 ? 0.0f : x > 1 ? 1.0f : x; }); });
  // Sine and cosine: exact on the R400/R500 opcode (in the model), within 0.002 of the R300 polynomial.
  const float tolerance = chip(id).group() == Group::R300 ? 2e-3f : 1e-4f;
  check_op(id, "SIN", 1, [](V a, V, V) { return splat(sinf(a.v[0])); }, tolerance);
  check_op(id, "COS", 1, [](V a, V, V) { return splat(cosf(a.v[0])); }, tolerance);
  for (float x : {-7.0f, -3.1f, -1.0f, 0.0f, 0.7f, 1.5707963f, 2.9f, 3.3f, 12.5f}) {
    char srcs[64];
    snprintf(srcs, sizeof(srcs), ", IMM[0].xxxx");
    for (const char* op : {"SIN", "COS"}) {
      std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n";
      char imm[96];
      snprintf(imm, sizeof(imm), "IMM[0] FLT32 {%.9g, 0.0, 0.0, 0.0}\n", x);
      text += imm;
      text += "0: MOV OUT[0], IN[0]\n1: ";
      text += op;
      text += " OUT[1]";
      text += srcs;
      text += "\n2: END\n";
      Compiled c;
      compile(c, text, id);
      CHECK(c.error == ShaderError::None);
      bool ok = false;
      const std::vector<Vec> out = execute(c, id, {kA}, {}, 2, &ok);
      const float want = op[0] == 'S' ? sinf(x) : cosf(x);
      CHECK(ok && fabsf(out[1].v[0] - want) <= tolerance && fabsf(out[1].v[3] - want) <= tolerance);
    }
  }
}

void test_transform_and_constants(uint16_t id) {
  // A transform with a matrix in CONST, an immediate, two constants in one instruction (legalised) and a three-temporary MAD.
  const char* text =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], COLOR\nDCL CONST[0..5]\nDCL TEMP[0..3]\n"
      "IMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n"
      "0: DP4 OUT[0].x, IN[0], CONST[0]\n1: DP4 OUT[0].y, IN[0], CONST[1]\n2: DP4 OUT[0].z, IN[0], CONST[2]\n3: DP4 OUT[0].w, IN[0], CONST[3]\n"
      "4: ADD TEMP[0], CONST[4], CONST[5]\n5: MUL TEMP[1], IN[1], IMM[0].yyyy\n6: MOV TEMP[2], IN[0]\n"
      "7: MAD TEMP[3], TEMP[0], TEMP[1], TEMP[2]\n8: ADD OUT[1], TEMP[3], IMM[0].zzzz\n9: END\n";
  Compiled c;
  compile(c, text, id);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) return;
  const gpu::ShaderMetadata& m = c.binary.metadata;
  CHECK(m.constant_rows == 7 && m.uniform_count == 28 && c.binary.uniforms.count() == 28);
  CHECK(c.binary.uniforms[5].kind == gpu::ShaderUniform::Kind::Constant && c.binary.uniforms[5].index == 1 && c.binary.uniforms[5].component == 1);
  CHECK(c.binary.uniforms[25].kind == gpu::ShaderUniform::Kind::Literal && c.binary.uniforms[25].bits == fb(2.0f));
  CHECK(m.attributes_used == 3 && m.output_count == 2 && m.outputs[0].location == 0 && m.outputs[1].location == 1);
  CHECK(m.target[kTargetOutputVtxFmt0] == (1u | 1u << 1) && m.target[kTargetOutputVtxFmt1] == 0);
  CHECK(m.code_bytes == c.binary.code.size() && m.code_bytes % 16 == 0 && m.target[kTargetInstructions] * 16 == m.code_bytes);
  // The macro MAD: some instruction has bit 7 set.
  bool macro = false;
  const ConstByteView code = c.binary.code.view();
  for (uint64_t k = 0; k < code.size(); k += 16) macro |= (code[k] & 0x80) != 0;
  CHECK(macro);
  uint32_t vap = 0;
  CHECK(pvs_vap_cntl(chip(id), 2, 2, m.target[kTargetTemporaries], false, &vap) && vap == m.target[kTargetVapCntl]);

  const std::vector<Vec> consts = {v4(1, 0, 0, 0.5f), v4(0, 2, 0, 0), v4(0, 0, 1, 0), v4(0, 0, 0, 1), v4(0.25f, 0.5f, 1, 2), v4(1, 1, 1, 1)};
  const Vec in0 = v4(1, 2, 3, 1), in1 = v4(0.5f, 0.25f, 0.125f, 1);
  bool ok = false;
  const std::vector<Vec> out = execute(c, id, {in0, in1}, consts, 2, &ok);
  CHECK(ok);
  CHECK(near(out[0].v[0], 1.5f) && near(out[0].v[1], 4) && near(out[0].v[2], 3) && near(out[0].v[3], 1));
  for (int k = 0; k < 4; ++k) {
    const float t0 = consts[4].v[k] + consts[5].v[k], t1 = in1.v[k] * 2;
    CHECK(near(out[1].v[k], t0 * t1 + in0.v[k] - 1.0f));
  }
}

void test_outputs_and_refusals() {
  Compiled c;
  compile(c, "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[3]\nDCL OUT[1], POSITION\nDCL OUT[2], FOG\nDCL OUT[3], COLOR[1]\nDCL OUT[4], PSIZE\n"
             "DCL OUT[5], GENERIC[0]\n0: MOV OUT[1], IN[0]\n1: MOV OUT[0], IN[0]\n2: MOV OUT[2], IN[0]\n3: MOV OUT[3], IN[0]\n"
             "4: MOV OUT[4], IN[0]\n5: MOV OUT[5], IN[0]\n6: END\n", kR420);
  CHECK(c.error == ShaderError::None);
  const gpu::ShaderMetadata& m = c.binary.metadata;
  // Position 0, point size 1, colour slots 2-3 (COLOR[1] reserves slot 0), GENERIC[0] 4, GENERIC[3] 5, FOG 6.
  CHECK(m.outputs[1].location == 0 && m.outputs[4].location == 1 && m.outputs[3].location == 3 && m.outputs[5].location == 4);
  CHECK(m.outputs[0].location == 5 && m.outputs[2].location == 6);
  CHECK(m.target[kTargetOutputVtxFmt0] == (1u | 1u << 1 | 1u << 2 | 1u << 16));
  CHECK(m.target[kTargetOutputVtxFmt1] == (4u | 4u << 3 | 4u << 6) && m.target[kTargetOutputVectors] == 7);
  CHECK(m.target[kTargetColorSlots] == 2 && m.target[kTargetTexcoordSets] == 3);

  auto error = [](const std::string& text, uint16_t id) {
    Compiled x;
    compile(x, text, id);
    return x.error;
  };
  const std::string head = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\n";
  CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n", kR300) == ShaderError::Unsupported);
  CHECK(error(head + "0: MOV TEMP[0], IN[0]\n1: END\n", kR300) == ShaderError::Unsupported);   // position never written
  CHECK(error(head + "DCL SAMP[0]\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n", kR300) == ShaderError::Unsupported);
  CHECK(error(head + "0: ELSE\n1: MOV OUT[0], IN[0]\n2: END\n", kR520) == ShaderError::Parse);
  CHECK(error(head + "0: ENDIF\n1: MOV OUT[0], IN[0]\n2: END\n", kR520) == ShaderError::Parse);
  CHECK(error(head + "0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: END\n", kR520) == ShaderError::Parse);
  CHECK(error(head + "0: UIF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: ENDIF\n3: END\n", kR520) == ShaderError::Unsupported);
  CHECK(error(head + "0: UADD OUT[0], IN[0], IN[0]\n1: END\n", kR520) == ShaderError::Unsupported);
  CHECK(error(head + "0: MOV OUT[0], IN[0]\n1: END\n", kRs690) == ShaderError::BadArgument);   // no vertex engine
  CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..32]\n0: MOV OUT[0], IN[0]\n1: END\n", kR300) == ShaderError::TooLarge);
  CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], COLOR[2]\n0: MOV OUT[0], IN[0]\n1: END\n", kR300) == ShaderError::Unsupported);
  CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", kR300) == ShaderError::Unsupported);
  // Nine texture-coordinate sets.
  std::string nine = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n";
  for (int k = 0; k < 9; ++k) nine += "DCL OUT[" + std::to_string(k + 1) + "], GENERIC[" + std::to_string(k) + "]\n";
  CHECK(error(nine + "0: MOV OUT[0], IN[0]\n1: END\n", kR300) == ShaderError::TooLarge);
  // 300 instructions: too many for R300 (256), fine for R500 (1024).
  std::string long_program = head;
  for (int k = 0; k < 300; ++k) long_program += std::to_string(k) + ": MOV OUT[0], IN[0]\n";
  long_program += "300: END\n";
  CHECK(error(long_program, kR300) == ShaderError::TooLarge);
  CHECK(error(long_program, kRv515) == ShaderError::None);
  // Both stages are offered (the fragment stage on the IGPs too, AmdR300FragmentCompilerTest covers it); a fragment program given
  // as a vertex program is refused; a parse error is reported with its line.
  const AmdR300ShaderBackend backend(c.arena, chip(kR520));
  CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
  CHECK(!AmdR300ShaderBackend(c.arena, chip(kRs690)).supports(gpu::ShaderBackendStage::Vertex));
  CHECK(AmdR300ShaderBackend(c.arena, chip(kRs690)).supports(gpu::ShaderBackendStage::Fragment));
  gpu::ShaderSource frag;
  frag.stage = gpu::ShaderBackendStage::Vertex;
  frag.text = StringView("FRAG\nDCL OUT[0], COLOR\n0: END\n");
  gpu::ShaderBinary fb_out(c.arena);
  CHECK(backend.compile(frag, gpu::ShaderOptions{}, fb_out) == ShaderError::BadArgument);
  CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: BOGUS OUT[0], IN[0]\n1: END\n", kR300) == ShaderError::Parse);
  CHECK(std::string(AmdR300ShaderBackend(c.arena, chip(kR300)).name()) == "ATI R300 PVS");
  CHECK(std::string(AmdR300ShaderBackend(c.arena, chip(kR420)).name()) == "ATI R400 PVS");
  CHECK(std::string(backend.name()) == "ATI R500 PVS");
  // max_code_bytes.
  Compiled small;
  const AmdR300ShaderBackend b2(small.arena, chip(kR300));
  gpu::ShaderSource vs;
  vs.text = StringView("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n");
  gpu::ShaderOptions limited;
  limited.max_code_bytes = 32;
  CHECK(b2.compile(vs, limited, small.binary) == ShaderError::TooLarge);
}

// IF / ELSE / ENDIF by predication: nested branches writing a temporary and the outputs, every combination of conditions (zero,
// positive and negative), a SIN inside a branch, and a write before the IF that a branch not taken must keep.
void test_branches(uint16_t id) {
  const char* text =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..1]\n"
      "0: MOV OUT[0], IN[0]\n1: MOV TEMP[0], IN[2]\n"
      "2: IF IN[1].xxxx\n"
      "3:   ADD TEMP[0].xy, TEMP[0], IN[0]\n"
      "4:   IF IN[1].yyyy\n"
      "5:     MUL TEMP[0].z, TEMP[0], IN[0]\n"
      "6:     MOV OUT[0].w, IN[1].zzzz\n"
      "7:   ELSE\n"
      "8:     SIN TEMP[0].w, IN[0].xxxx\n"
      "9:   ENDIF\n"
      "10: ELSE\n"
      "11:  MOV TEMP[0].x, IN[0].wwww\n"
      "12: ENDIF\n"
      "13: MOV OUT[1], TEMP[0]\n14: END\n";
  Compiled c;
  compile(c, text, id);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) {
    printf("  branches on %04x: %s\n", id, c.binary.message);
    return;
  }
  const float tolerance = chip(id).group() == Group::R300 ? 2e-3f : 1e-4f;
  for (int mask = 0; mask < 4; ++mask) {
    for (float sign : {1.0f, -1.0f}) {
      const Vec in1 = v4(mask & 1 ? 2.5f * sign : 0.0f, mask & 2 ? -0.5f * sign : 0.0f, 7.0f, 0);
      Vec t = kC, pos = kA;
      if (in1.v[0] != 0) {
        t.v[0] += kA.v[0], t.v[1] += kA.v[1];
        if (in1.v[1] != 0) {
          t.v[2] *= kA.v[2];
          pos.v[3] = 7.0f;
        } else {
          t.v[3] = sinf(kA.v[0]);
        }
      } else {
        t.v[0] = kA.v[3];
      }
      bool ok = false;
      const std::vector<Vec> out = execute(c, id, {kA, in1, kC}, {}, 2, &ok);
      bool good = ok;
      for (int k = 0; k < 4; ++k) good &= near(out[1].v[k], t.v[k], k == 3 ? tolerance : 1e-5f) && near(out[0].v[k], pos.v[k]);
      CHECK(good);
      if (!good) {
        printf("  branches on %04x, mask %d: got (%g %g %g %g) (%g %g %g %g)\n", id, mask, out[1].v[0], out[1].v[1], out[1].v[2],
               out[1].v[3], out[0].v[0], out[0].v[1], out[0].v[2], out[0].v[3]);
      }
    }
  }
  // Nesting deep enough to run out of the 32 temporaries.
  std::string deep = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..9]\n";
  for (int k = 0; k < 12; ++k) deep += std::to_string(k) + ": IF IN[0].xxxx\n";
  deep += "20: MOV OUT[0], IN[0]\n";
  for (int k = 0; k < 12; ++k) deep += std::to_string(30 + k) + ": ENDIF\n";
  deep += "50: END\n";
  Compiled d;
  compile(d, deep, id);
  CHECK(d.error == ShaderError::TooLarge);
}

// The internal constant bit patterns are the values they name.
void test_internal_constants() {
  Compiled c;
  compile(c, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: SIN OUT[0], IN[0]\n1: END\n", kR300);
  CHECK(c.error == ShaderError::None && c.binary.uniforms.count() == 8);
  if (c.binary.uniforms.count() != 8) return;
  const float want[8] = {1.0f / 6.2831853f, 0.5f, 6.2831853f, -3.14159265f, 4.0f / 3.14159265f, -4.0f / (3.14159265f * 3.14159265f), 0.225f, 0.75f};
  for (int k = 0; k < 8; ++k) CHECK(near(__builtin_bit_cast(float, c.binary.uniforms[k].bits), want[k], 1e-6f));
}

}  // namespace

int main() {
  test_operations(kR300);
  test_operations(kR420);
  test_operations(kR520);
  test_transform_and_constants(kR300);
  test_transform_and_constants(kRv515);
  test_branches(kR300);
  test_branches(kR420);
  test_branches(kR520);
  test_outputs_and_refusals();
  test_internal_constants();
  if (g_failed) {
    printf("AmdR300ShaderBackendTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300ShaderBackendTest: all passed\n");
  return 0;
}
