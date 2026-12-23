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

// The IShaderBackend of the unit (DriverArchitecture.md 4.4): GFX8 and GFX11/GFX11.5 through the compilers that were in the tree, with the
// code byte for byte what those compilers produce and the metadata and target words filled from their ShaderInfo; GFX6/7, GFX9, GFX10/10.3,
// GFX11.7 and GFX12 through the unit's compiler (AmdIsaTgsiCompiler), with its code and TgsiProgramInfo; GFX12.5, GFX13 and CDNA refused;
// the error paths of the interface; allocation failure at every index.
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaPixelState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"

using namespace hardware::amd_isa;
using hardware::gpu::ShaderBackendStage;
using hardware::gpu::ShaderBinary;
using hardware::gpu::ShaderError;
using hardware::gpu::ShaderLink;
using hardware::gpu::ShaderOptions;
using hardware::gpu::ShaderSource;
using amdisatest::level;

namespace {

amdisatest::TestAllocator g_alloc;

const char kVertex[] =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL CONST[0..3]\n"
    "DCL TEMP[0]\n"
    "  0: MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "  1: MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "  2: MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "  3: ADD OUT[0], TEMP[0], CONST[3]\n"
    "  4: MOV OUT[1], IN[2]\n"
    "  5: MOV OUT[2], IN[2]\n"
    "  6: END\n";

const char kFragment[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "  1: MUL OUT[0], TEMP[0], IN[1]\n"
    "  2: MOV OUT[1], IN[1]\n"
    "  3: END\n";

const char kBroadcast[] =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";

bool same_code(const ShaderBinary& out, ArrayView<const uint32_t> words) {
  if (out.code.size() != words.size() * 4) return false;
  const ConstByteView bytes = out.code.view();
  uint32_t i = 0;
  for (const uint32_t w : words) {
    const uint32_t got = bytes[i] | bytes[i + 1] << 8 | bytes[i + 2] << 16 | static_cast<uint32_t>(bytes[i + 3]) << 24;
    if (got != w) return false;
    i += 4;
  }
  return true;
}

ShaderSource text_source(ShaderBackendStage stage, const char* text) {
  ShaderSource s;
  s.stage = stage;
  s.text = StringView(text);
  return s;
}

void test_identity() {
  CHECK(compiler_for(level(GfxLevel::Gfx8)) == AmdIsaCompiler::Gcn);
  CHECK(compiler_for(level(GfxLevel::Gfx11)) == AmdIsaCompiler::Rdna3 && compiler_for(level(GfxLevel::Gfx11_5)) == AmdIsaCompiler::Rdna3);
  const struct {
    GfxLevel level;
    const char* name;
  } unit[] = {{GfxLevel::Gfx6, "AMD GCN1 (GFX6)"},       {GfxLevel::Gfx7, "AMD GCN2 (GFX7)"},   {GfxLevel::Gfx9, "AMD GCN5 (GFX9)"},
              {GfxLevel::Gfx10, "AMD RDNA1 (GFX10)"},    {GfxLevel::Gfx10_3, "AMD RDNA2 (GFX10.3)"}, {GfxLevel::Gfx11_7, "AMD GFX11.7"},
              {GfxLevel::Gfx12, "AMD RDNA4 (GFX12)"}};
  for (const auto& u : unit) {
    CHECK(compiler_for(level(u.level)) == AmdIsaCompiler::Unit);
    const AmdIsaShaderBackend b(g_alloc, level(u.level));
    CHECK(strcmp(b.name(), u.name) == 0 && b.supports(ShaderBackendStage::Vertex) && b.supports(ShaderBackendStage::Fragment));
    CHECK(!b.supports(ShaderBackendStage::Compute) && !b.supports(ShaderBackendStage::Geometry));
  }
  for (const GfxLevel l : {GfxLevel::Gfx12_5, GfxLevel::Gfx13}) {
    CHECK(compiler_for(level(l)) == AmdIsaCompiler::None);
    const AmdIsaShaderBackend b(g_alloc, level(l));
    CHECK(!b.supports(ShaderBackendStage::Vertex) && !b.supports(ShaderBackendStage::Fragment) && strstr(b.name(), "no compiler") != nullptr);
    ShaderBinary out(g_alloc);
    CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), ShaderOptions(), out) == ShaderError::Unsupported);
    CHECK(out.message[0] != '\0');
  }
  CHECK(compiler_for(cdna_target(Cdna::Gfx90a)) == AmdIsaCompiler::None);
  CHECK(strstr(AmdIsaShaderBackend(g_alloc, cdna_target(Cdna::Gfx90a)).name(), "no compiler") != nullptr);
  const AmdIsaShaderBackend g8(g_alloc, level(GfxLevel::Gfx8));
  CHECK(strcmp(g8.name(), "AMD GCN3 (GFX8)") == 0 && g8.supports(ShaderBackendStage::Vertex) && g8.supports(ShaderBackendStage::Fragment));
  CHECK(!g8.supports(ShaderBackendStage::Compute) && !g8.supports(ShaderBackendStage::Geometry) && !g8.supports(ShaderBackendStage::Hull));
  CHECK(strcmp(AmdIsaShaderBackend(g_alloc, level(GfxLevel::Gfx11)).name(), "AMD RDNA3 (GFX11)") == 0);
  CHECK(strcmp(AmdIsaShaderBackend(g_alloc, level(GfxLevel::Gfx11_5)).name(), "AMD RDNA3.5 (GFX11.5)") == 0);
}

// The levels the unit's own compiler serves: the code is what compile_tgsi_program gives, the metadata and target words come from its
// TgsiProgramInfo.
void test_unit_compiler() {
  for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx7, GfxLevel::Gfx9, GfxLevel::Gfx10, GfxLevel::Gfx10_3, GfxLevel::Gfx11_7, GfxLevel::Gfx12}) {
    const bool ngg = !below(level(l), GfxLevel::Gfx11);
    const AmdIsaShaderBackend b(g_alloc, level(l));
    {
      ShaderBinary out(g_alloc);
      CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), ShaderOptions(), out) == ShaderError::None);
      gcn::TgsiShader sh(g_alloc);
      const char* error = "";
      uint32_t line = 0;
      CHECK(gcn::parse_tgsi(g_alloc, StringView(kVertex), &sh, &error, &line));
      List<uint32_t> code(g_alloc);
      TgsiProgramInfo info;
      CHECK(compile_tgsi_program(g_alloc, level(l), sh, TgsiCompileOptions(), code, &info).status == TgsiCompileStatus::Ok);
      CHECK(same_code(out, code.view()));
      const auto& m = out.metadata;
      CHECK(m.stage == ShaderBackendStage::Vertex && m.code_bytes == code.count() * 4 && m.code_alignment == 256);
      CHECK(m.attributes_used == 0b101 && m.inputs[0].location == 0 && m.inputs[1].location == ShaderLink::kNoLocation);
      CHECK(m.outputs[0].location == ShaderLink::kNoLocation && m.outputs[1].location == 0 && m.outputs[2].location == 1);
      CHECK(m.constant_rows == 4 && m.vector_registers == info.vgprs && m.scalar_registers == info.sgprs);
      CHECK(m.target[kTargetLevel] == static_cast<uint32_t>(l) && m.target[kTargetAbi] == (ngg ? kAbiTgsiNgg : kAbiTgsiLegacy));
      CHECK(m.target[kTargetWaveSize] == (ngg ? 32u : 64u) && m.target[kTargetParamExports] == 2 && m.target[kTargetCodeDwords] == code.count());
      CHECK(m.target[kTargetUserSgprs] == (ngg ? tgsi_abi::kNggVsUserSgprs : tgsi_abi::kLegacyUserSgprs));
      CHECK(((m.target[kTargetFlags] & kTargetFlagGsAllocReq) != 0) == ngg);
    }
    {
      ShaderBinary out(g_alloc);
      CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kFragment), ShaderOptions(), out) == ShaderError::None);
      const auto& m = out.metadata;
      CHECK(m.stage == ShaderBackendStage::Fragment && m.inputs[0].location == 0 && m.inputs[1].location == 1 && m.inputs[1].flat);
      CHECK(m.color_outputs == 0b11 && m.samplers_used == 1 && !m.discards && !m.writes_depth);
      CHECK(m.target[kTargetPsInputEna] == tgsi_abi::kPsInputPerspCenter && m.target[kTargetPsInputs] == 2);
      const uint32_t format = static_cast<uint32_t>(ngg ? SpiExportFormat::Fp16Abgr : SpiExportFormat::Abgr32);
      CHECK(m.target[kTargetColorFormat] == (format | format << 4));
    }
    {
      ShaderOptions three;
      three.color_targets = 3;
      ShaderBinary fs(g_alloc);
      CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kBroadcast), three, fs) == ShaderError::None);
      CHECK(fs.metadata.color_outputs == 0b111 && (fs.metadata.target[kTargetFlags] & kTargetFlagColor0Broadcast) != 0);
      ShaderOptions none;
      none.color_targets = 0;
      CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kBroadcast), none, fs) == ShaderError::BadArgument);
    }
    {
      ShaderOptions small;
      small.max_code_bytes = 16;
      ShaderBinary out(g_alloc);
      CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), small, out) == ShaderError::TooLarge);
      ShaderOptions piece;
      piece.standalone = false;
      CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), piece, out) == ShaderError::Unsupported);
    }
  }
}

void test_gfx8() {
  const AmdIsaShaderBackend b(g_alloc, level(GfxLevel::Gfx8));
  {
    ShaderBinary out(g_alloc);
    CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), ShaderOptions(), out) == ShaderError::None);
    // The same program through the GFX8 compiler directly.
    gcn::TgsiShader sh(g_alloc);
    const char* error = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(g_alloc, StringView(kVertex), &sh, &error, &line));
    gcn::Code code(g_alloc);
    gcn::ShaderInfo info;
    CHECK(gcn::compile_tgsi(sh, code, &info, &error));
    CHECK(same_code(out, code.words()));
    const auto& m = out.metadata;
    CHECK(m.stage == ShaderBackendStage::Vertex && m.code_bytes == code.size() * 4 && m.code_alignment == 256);
    CHECK(m.input_count == 3 && m.output_count == 3 && m.attributes_used == info.attributes_used && m.attributes_used == 0b101);
    CHECK(m.inputs[0].location == 0 && m.inputs[1].location == ShaderLink::kNoLocation && m.inputs[2].location == 2);
    CHECK(m.outputs[0].semantic == gcn::TgsiSemantic::Position && m.outputs[0].location == ShaderLink::kNoLocation);
    CHECK(m.outputs[1].semantic == gcn::TgsiSemantic::Generic && m.outputs[1].semantic_index == 0 && m.outputs[1].location == 0);
    CHECK(m.outputs[2].semantic_index == 1 && m.outputs[2].location == 1);
    CHECK(m.constant_rows == 4 && m.vector_registers == info.vgprs && m.scalar_registers == info.sgprs && m.color_outputs == 0);
    CHECK(m.target[kTargetLevel] == static_cast<uint32_t>(GfxLevel::Gfx8) && m.target[kTargetAbi] == kAbiGcnGfx8);
    CHECK(m.target[kTargetUserSgprs] == gcn::abi::kUserSgprs && m.target[kTargetParamExports] == 2 && m.target[kTargetWaveSize] == 64);
    CHECK(m.target[kTargetCodeDwords] == code.size() && m.target[kTargetPsInputEna] == 0 && m.target[kTargetFlags] == 0);
  }
  {
    ShaderBinary out(g_alloc);
    CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kFragment), ShaderOptions(), out) == ShaderError::None);
    const auto& m = out.metadata;
    CHECK(m.stage == ShaderBackendStage::Fragment && m.input_count == 2 && m.output_count == 2);
    CHECK(m.inputs[0].location == 0 && !m.inputs[0].flat && m.inputs[1].location == 1 && m.inputs[1].flat);
    CHECK(m.outputs[0].location == 0 && m.outputs[1].location == 1 && m.color_outputs == 0b11 && m.samplers_used == 1);
    CHECK(m.target[kTargetPsInputEna] == gcn::abi::kPsInputEnablePerspCenter && m.target[kTargetPsInputs] == 2 && !m.discards);
  }
  {
    // A parsed program is used as it is.
    gcn::TgsiShader sh(g_alloc);
    const char* error = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(g_alloc, StringView(kFragment), &sh, &error, &line));
    ShaderSource s;
    s.stage = ShaderBackendStage::Fragment;
    s.parsed = &sh;
    ShaderBinary out(g_alloc);
    CHECK(b.compile(s, ShaderOptions(), out) == ShaderError::None && out.code.size() > 0);
  }
}

void test_gfx11() {
  for (const GfxLevel l : {GfxLevel::Gfx11, GfxLevel::Gfx11_5}) {
    const AmdIsaShaderBackend b(g_alloc, level(l));
    ShaderBinary out(g_alloc);
    CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), ShaderOptions(), out) == ShaderError::None);
    gcn::TgsiShader sh(g_alloc);
    const char* error = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(g_alloc, StringView(kVertex), &sh, &error, &line));
    rdna3::Code code(g_alloc);
    rdna3::ShaderInfo info;
    CHECK(rdna3::compile_tgsi(sh, code, &info, &error));
    CHECK(same_code(out, code.words()));
    const auto& m = out.metadata;
    CHECK(m.target[kTargetAbi] == kAbiRdna3Ngg && m.target[kTargetWaveSize] == 32 && m.target[kTargetLevel] == static_cast<uint32_t>(l));
    CHECK(m.target[kTargetUserSgprs] == info.user_sgprs && m.target[kTargetParamExports] == 2 && m.outputs[2].location == 1);

    // FS_COLOR0_WRITES_ALL_CBUFS with three targets: three colours, the broadcast flag.
    ShaderOptions three;
    three.color_targets = 3;
    ShaderBinary fs(g_alloc);
    CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kBroadcast), three, fs) == ShaderError::None);
    CHECK(fs.metadata.color_outputs == 0b111 && (fs.metadata.target[kTargetFlags] & kTargetFlagColor0Broadcast) != 0);
    ShaderOptions none;
    none.color_targets = 0;
    CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kBroadcast), none, fs) == ShaderError::BadArgument);
    none.color_targets = 9;
    CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kBroadcast), none, fs) == ShaderError::BadArgument);
  }
}


// Every program the existing compilers accept must pass the unit's decoder check (the backend refuses it otherwise).
#define VS_HEAD "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0..3]\n" \
                "IMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] UINT32 {3, 2, 16777215, 0}\n"
#define FS_HEAD2 "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR\nDCL CONST[0..3]\n" \
                 "DCL TEMP[0..3]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] UINT32 {3, 2, 16777215, 0}\n"
const char* const kBodies[] = {
    "  0: ADD TEMP[0], IN[0], CONST[0]\n  1: SUB TEMP[1], TEMP[0], IMM[0]\n  2: MAD TEMP[2], TEMP[1], CONST[1], -TEMP[0]\n"
    "  3: MOV OUT[0], TEMP[2]\n  4: MOV OUT[1], |TEMP[1]|\n",
    "  0: DP3 TEMP[0].x, IN[0], CONST[0]\n  1: DP4 TEMP[0].y, IN[0], CONST[1]\n  2: DP2 TEMP[0].z, IN[0], IN[1]\n"
    "  3: XPD TEMP[1], IN[0], IN[1]\n  4: MOV OUT[0], TEMP[0]\n  5: MOV OUT[1], TEMP[1]\n",
    "  0: RCP TEMP[0].x, IN[0].xxxx\n  1: RSQ TEMP[0].y, IN[0].yyyy\n  2: SQRT TEMP[0].z, IN[0].zzzz\n  3: EX2 TEMP[0].w, IN[0].wwww\n"
    "  4: LG2 TEMP[1].x, IN[1].xxxx\n  5: POW TEMP[1].y, IN[1].xxxx, IN[1].yyyy\n  6: SIN TEMP[1].z, IN[1].zzzz\n  7: COS TEMP[1].w, IN[1].wwww\n"
    "  8: MOV OUT[0], TEMP[0]\n  9: MOV OUT[1], TEMP[1]\n",
    "  0: FRC TEMP[0], IN[0]\n  1: FLR TEMP[1], IN[0]\n  2: CEIL TEMP[2], IN[1]\n  3: TRUNC TEMP[3], IN[1]\n  4: MAX TEMP[0], TEMP[0], TEMP[1]\n"
    "  5: MIN TEMP[2], TEMP[2], TEMP[3]\n  6: LRP TEMP[0], IMM[0].xxxx, TEMP[0], TEMP[2]\n  7: SSG TEMP[1], IN[0]\n"
    "  8: CMP TEMP[3], IN[0], TEMP[0], TEMP[1]\n  9: MOV OUT[0], TEMP[3]\n 10: MOV OUT[1], TEMP[0]\n",
    "  0: SLT TEMP[0], IN[0], IN[1]\n  1: SGE TEMP[1], IN[0], IN[1]\n  2: SEQ TEMP[2], IN[0], IN[1]\n  3: SNE TEMP[3], IN[0], IN[1]\n"
    "  4: ADD TEMP[0], TEMP[0], TEMP[1]\n  5: ADD TEMP[2], TEMP[2], TEMP[3]\n  6: MOV OUT[0], TEMP[0]\n  7: MOV OUT[1], TEMP[2]\n",
    "  0: F2I TEMP[0], IN[0]\n  1: UADD TEMP[1], TEMP[0], IMM[1]\n  2: UMUL TEMP[1], TEMP[1], IMM[1].yyyy\n  3: AND TEMP[2], TEMP[1], IMM[1].zzzz\n"
    "  4: SHL TEMP[2], TEMP[2], IMM[1].yyyy\n  5: USHR TEMP[3], TEMP[2], IMM[1].xxxx\n  6: XOR TEMP[3], TEMP[3], TEMP[0]\n"
    "  7: I2F TEMP[0], TEMP[3]\n  8: U2F TEMP[1], TEMP[2]\n  9: MOV OUT[0], TEMP[0]\n 10: MOV OUT[1], TEMP[1]\n",
    "  0: FSLT TEMP[0].x, IN[0].xxxx, IN[1].xxxx\n  1: IF TEMP[0].xxxx\n  2: MOV TEMP[1], IN[0]\n  3: ELSE\n  4: MOV TEMP[1], IN[1]\n"
    "  5: ENDIF\n  6: MOV OUT[0], TEMP[1]\n  7: MOV OUT[1], TEMP[1]\n",
};
const char* const kFsBodies[] = {
    "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n  1: MUL OUT[0], TEMP[0], IN[1]\n",
    "  0: TXB TEMP[0], IN[0], SAMP[0], 2D\n  1: TXL TEMP[1], IN[0], SAMP[0], 2D\n  2: ADD OUT[0], TEMP[0], TEMP[1]\n",
    "  0: SLT TEMP[0].x, IN[0].xxxx, IMM[0].wwww\n  1: KILL_IF -TEMP[0].xxxx\n  2: MOV OUT[0], IN[0]\n",
};

void test_corpus() {
  uint32_t compiled = 0;
  for (const GfxLevel l : {GfxLevel::Gfx8, GfxLevel::Gfx11, GfxLevel::Gfx11_5}) {
    const AmdIsaShaderBackend b(g_alloc, level(l));
    const auto check = [&](const char* head, const char* body, ShaderBackendStage stage) {
      char text[2048];
      const int n = snprintf(text, sizeof(text), "%s%s 99: END\n", head, body);
      CHECK(n > 0 && n < static_cast<int>(sizeof(text)));
      gcn::TgsiShader sh(g_alloc);
      const char* error = "";
      uint32_t line = 0;
      if (!gcn::parse_tgsi(g_alloc, StringView(text), &sh, &error, &line)) return;
      bool direct = false;
      if (l == GfxLevel::Gfx8) {
        gcn::Code code(g_alloc);
        gcn::ShaderInfo info;
        direct = gcn::compile_tgsi(sh, code, &info, &error);
      } else {
        rdna3::Code code(g_alloc);
        rdna3::ShaderInfo info;
        direct = rdna3::compile_tgsi(sh, code, &info, &error);
      }
      if (!direct) return;
      ShaderBinary out(g_alloc);
      const ShaderError e = b.compile(text_source(stage, text), ShaderOptions(), out);
      if (e != ShaderError::None) printf("  %s: %s (%s)\n", level_name(l), out.message, body);
      CHECK(e == ShaderError::None);
      compiled += e == ShaderError::None;
    };
    for (const char* body : kBodies) check(VS_HEAD, body, ShaderBackendStage::Vertex);
    for (const char* body : kFsBodies) check(FS_HEAD2, body, ShaderBackendStage::Fragment);
  }
  CHECK(compiled >= 20);
}

void test_errors() {
  const AmdIsaShaderBackend b(g_alloc, level(GfxLevel::Gfx8));
  ShaderBinary out(g_alloc);
  CHECK(b.compile(text_source(ShaderBackendStage::Compute, kVertex), ShaderOptions(), out) == ShaderError::BadArgument);
  CHECK(b.compile(text_source(ShaderBackendStage::Fragment, kVertex), ShaderOptions(), out) == ShaderError::BadArgument);
  ShaderSource empty;
  CHECK(b.compile(empty, ShaderOptions(), out) == ShaderError::BadArgument);
  CHECK(b.compile(text_source(ShaderBackendStage::Vertex, "VERT\nDCL BOGUS\n"), ShaderOptions(), out) == ShaderError::Parse && out.line != 0);
  ShaderOptions piece;
  piece.standalone = false;
  CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), piece, out) == ShaderError::Unsupported);
  ShaderOptions small;
  small.max_code_bytes = 16;
  CHECK(b.compile(text_source(ShaderBackendStage::Vertex, kVertex), small, out) == ShaderError::TooLarge);
  // What the compiler cannot express comes back as Unsupported with its message.
  const char kNested[] =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0]\n"
      "  0: IF IN[0].xxxx\n  1: IF IN[0].xxxx\n  2: IF IN[0].xxxx\n  3: IF IN[0].xxxx\n  4: IF IN[0].xxxx\n  5: IF IN[0].xxxx\n"
      "  6: IF IN[0].xxxx\n  7: IF IN[0].xxxx\n  8: IF IN[0].xxxx\n  9: MOV OUT[0], IN[0]\n 10: ENDIF\n 11: ENDIF\n 12: ENDIF\n 13: ENDIF\n"
      " 14: ENDIF\n 15: ENDIF\n 16: ENDIF\n 17: ENDIF\n 18: ENDIF\n 19: END\n";
  const ShaderError nested = b.compile(text_source(ShaderBackendStage::Fragment, kNested), ShaderOptions(), out);
  CHECK(nested == ShaderError::Unsupported || nested == ShaderError::Parse);
  CHECK(out.message != nullptr && out.message[0] != '\0');
}

void test_out_of_memory() {
  for (const GfxLevel l : {GfxLevel::Gfx8, GfxLevel::Gfx11, GfxLevel::Gfx9, GfxLevel::Gfx12}) {
    const AmdIsaShaderBackend b(g_alloc, level(l));
    for (const char* text : {kVertex, kFragment}) {
      const ShaderBackendStage stage = text == kVertex ? ShaderBackendStage::Vertex : ShaderBackendStage::Fragment;
      bool succeeded = false;
      for (int64_t n = 0; n < 4096 && !succeeded; ++n) {
        const uint64_t live = g_alloc.live;
        {
          ShaderBinary out(g_alloc);
          g_alloc.fail_after = n;
          const ShaderError e = b.compile(text_source(stage, text), ShaderOptions(), out);
          g_alloc.fail_after = -1;
          succeeded = e == ShaderError::None;
          if (!succeeded) CHECK(e == ShaderError::OutOfMemory || e == ShaderError::Unsupported || e == ShaderError::Parse);
        }
        CHECK(g_alloc.live == live);
      }
      CHECK(succeeded);
    }
  }
}

}  // namespace

int main() {
  test_identity();
  test_gfx8();
  test_gfx11();
  test_unit_compiler();
  test_corpus();
  test_errors();
  test_out_of_memory();
  CHECK(g_alloc.live == 0);
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaBackendTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaBackendTest: all passed\n");
  return 0;
}
