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

// Host test of the shader-compiler contract (Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp): a small backend written here, in the way a shader ISA
// unit writes its own, is driven as a device family unit drives one. It checks what the shared helpers do (shader_parsed_source, shader_append_words,
// shader_error_name), that every ShaderError can be told apart with a message, and that code, uniforms and metadata come out as they were produced.
//
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src tests/GpuShaderBackendTest.cpp tests/KernelStubs.cpp src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp src/Emulation/SoftFloat.cpp
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

using namespace hardware;
using namespace hardware::gpu;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The words of ShaderMetadata::target this backend defines (an ISA unit's header names its own like this).
constexpr uint32_t kTargetInstructionCount = 0, kTargetRevision = 1, kTargetColorTargets = 2;

// "Toy ISA": one 32-bit word per TGSI instruction (the opcode in the low byte, the destination index above it), a 64-bit end marker when stand-alone.
// It has vertex and fragment stages, no texturing, at most 64 instructions, and reads its constants through a uniform stream.
class ToyBackend final : public IShaderBackend {
 public:
  explicit ToyBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  static constexpr uint64_t kEndMarker = 0x00C0FFEE'DEADBEEFull;
  static constexpr uint32_t kMaxInstructions = 64;

  const char* name() const override { return "Toy ISA 1"; }
  bool supports(ShaderBackendStage stage) const override { return stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment; }
  ShaderError compile(const ShaderSource& source, const ShaderOptions& options, ShaderBinary& out) const override {
    if (!supports(source.stage)) [[unlikely]] {
      out.message = "the Toy ISA has no such stage";
      return ShaderError::BadArgument;
    }
    gcn::TgsiShader storage(allocator_);
    ShaderError error = ShaderError::None;
    const gcn::TgsiShader* program = shader_parsed_source(allocator_, source, storage, out, &error);
    if (!program) [[unlikely]] return error;
    out.code.clear();
    out.uniforms.clear();
    out.metadata = ShaderMetadata();
    out.message = "";
    out.line = 0;
    if (program->instructions.count() > kMaxInstructions) [[unlikely]] {
      out.message = "more than 64 instructions";
      return ShaderError::TooLarge;
    }
    ShaderMetadata& meta = out.metadata;
    uint32_t words[kMaxInstructions];
    uint32_t count = 0;
    for (const gcn::TgsiInst& inst : program->instructions.view()) {
      if (inst.op == gcn::TgsiOp::Tex || inst.op == gcn::TgsiOp::Txb || inst.op == gcn::TgsiOp::Txl) [[unlikely]] {
        out.message = "the Toy ISA cannot sample textures";
        out.line = inst.line;
        return ShaderError::Unsupported;
      }
      meta.discards |= inst.op == gcn::TgsiOp::Kill || inst.op == gcn::TgsiOp::KillIf;
      for (uint32_t s = 0; s < inst.src_count; ++s) {
        const gcn::TgsiSrc& src = inst.src[s];
        if (src.file == gcn::TgsiFile::In && src.index < 32) meta.attributes_used |= 1u << src.index;
        if (src.file != gcn::TgsiFile::Const) continue;
        if (src.index >= meta.constant_rows) meta.constant_rows = src.index + 1u;
        ShaderUniform uniform;
        uniform.kind = ShaderUniform::Kind::Constant;
        uniform.index = src.index;
        uniform.component = src.swizzle[0];
        if (!out.uniforms.push_back(uniform)) [[unlikely]] return ShaderError::OutOfMemory;
      }
      words[count++] = static_cast<uint32_t>(inst.op) | (uint32_t{inst.dst.index} << 8) | (uint32_t{inst.dst.mask} << 24);
    }
    if (!shader_append_words(out.code, ArrayView<const uint32_t>(words, count))) [[unlikely]] return ShaderError::OutOfMemory;
    if (options.standalone) {
      const uint64_t end[1] = {kEndMarker};
      ShaderUniform literal;
      literal.kind = ShaderUniform::Kind::Literal;
      literal.bits = 0x3F800000;                    // 1.0 as its bit pattern: nothing here computes in floating point
      if (!shader_append_words(out.code, ArrayView<const uint64_t>(end, 1)) || !out.uniforms.push_back(literal)) [[unlikely]] return ShaderError::OutOfMemory;
    }
    if (options.max_code_bytes != 0 && out.code.size() > options.max_code_bytes) [[unlikely]] {
      out.message = "the code does not fit";
      return ShaderError::TooLarge;
    }
    meta.stage = source.stage;
    meta.code_bytes = static_cast<uint32_t>(out.code.size());
    meta.code_alignment = 8;
    meta.input_count = program->inputs;
    meta.output_count = program->outputs;
    for (uint32_t i = 0; i < program->inputs; ++i) {
      meta.inputs[i].semantic = program->input_semantic[i];
      meta.inputs[i].semantic_index = program->input_semantic_index[i];
      meta.inputs[i].flat = program->input_flat[i];
      meta.inputs[i].location = static_cast<uint16_t>(i);
    }
    uint16_t next = 0;
    for (uint32_t i = 0; i < program->outputs; ++i) {
      meta.outputs[i].semantic = program->output_semantic[i];
      meta.outputs[i].semantic_index = program->output_semantic_index[i];
      const bool linked = program->output_semantic[i] == gcn::TgsiSemantic::Generic;
      meta.outputs[i].location = linked ? next : ShaderLink::kNoLocation;
      next += linked;
      if (program->fragment && program->output_semantic[i] == gcn::TgsiSemantic::Color) meta.color_outputs |= 1u << program->output_semantic_index[i];
    }
    if (program->fragment && program->color0_writes_all_cbufs) meta.color_outputs = (1u << options.color_targets) - 1;
    meta.writes_depth = options.write_depth;
    meta.uniform_count = static_cast<uint32_t>(out.uniforms.count());
    meta.vector_registers = program->temps;
    meta.target[kTargetInstructionCount] = count;
    meta.target[kTargetRevision] = options.target_revision;
    meta.target[kTargetColorTargets] = options.color_targets;
    return ShaderError::None;
  }

 private:
  allocators::IAllocator& allocator_;
};

const char* const kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[3]\nDCL CONST[0..3]\nDCL TEMP[0]\n"
    "  0: MUL TEMP[0], CONST[0], IN[0].xxxx\n  1: MAD TEMP[0], CONST[1].yyyy, IN[0].yyyy, TEMP[0]\n  2: ADD OUT[0], TEMP[0], CONST[3]\n  3: MOV OUT[1], IN[1]\n  4: MOV OUT[2], IN[1]\n  5: END\n";
const char* const kFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
const char* const kTexFragment = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n  0: MOV OUT[0], IN[0]\n  1: TEX OUT[0], IN[0], SAMP[0], 2D\n  2: END\n";

uint32_t word_at(ConstByteView code, uint64_t index) {
  const ConstByteView w = code.subview(index * 4, 4);
  return uint32_t{w[0]} | uint32_t{w[1]} << 8 | uint32_t{w[2]} << 16 | uint32_t{w[3]} << 24;
}

void test_names() {
  CHECK(StringView(shader_error_name(ShaderError::None)).equals("none") && StringView(shader_error_name(ShaderError::Parse)).equals("parse error") &&
        StringView(shader_error_name(ShaderError::Unsupported)).equals("unsupported") && StringView(shader_error_name(ShaderError::TooLarge)).equals("too large") &&
        StringView(shader_error_name(ShaderError::OutOfMemory)).equals("out of memory") && StringView(shader_error_name(ShaderError::BadArgument)).equals("bad argument"));
  CHECK(shader_error_name(static_cast<ShaderError>(200)) != nullptr && StringView(shader_error_name(static_cast<ShaderError>(6))).equals("bad argument"));
  static_assert(ShaderLink::kNoLocation == 0xFFFF && ShaderMetadata::kTargetWords == 32 && ShaderMetadata::kMaxInputs == gcn::TgsiShader::kMaxInputs &&
                ShaderMetadata::kMaxOutputs == gcn::TgsiShader::kMaxOutputs);
  const ShaderOptions defaults;
  CHECK(defaults.color_targets == 1 && !defaults.write_depth && defaults.standalone && defaults.max_code_bytes == 0 && defaults.target_revision == 0);
  const ShaderMetadata empty;
  CHECK(empty.code_bytes == 0 && empty.code_alignment == 4 && empty.inputs[0].location == ShaderLink::kNoLocation && empty.target[31] == 0 && !empty.discards);
}

void test_append_words() {
  DmaArena arena;
  {
    ByteBuffer code(arena);
    const uint32_t words32[] = {0x11223344, 0xAABBCCDD};
    const uint64_t words64[] = {0x0102030405060708ull};
    CHECK(shader_append_words(code, ArrayView<const uint32_t>(words32, 2)) && code.size() == 8);
    CHECK(shader_append_words(code, ArrayView<const uint64_t>(words64, 1)) && code.size() == 16);
    const uint8_t wanted[16] = {0x44, 0x33, 0x22, 0x11, 0xDD, 0xCC, 0xBB, 0xAA, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01};
    CHECK(code.view().equals(ConstByteView(wanted, 16)));
    // Nothing to append is fine; no memory is reported.
    CHECK(shader_append_words(code, ArrayView<const uint32_t>()) && shader_append_words(code, ArrayView<const uint64_t>()) && code.size() == 16);
    ByteBuffer none(arena);
    arena.fail_after(0);
    CHECK(!shader_append_words(none, ArrayView<const uint32_t>(words32, 2)) && !shader_append_words(none, ArrayView<const uint64_t>(words64, 1)));
    arena.clear_failures();
  }
  CHECK(arena.live_heap_allocations() == 0);
}

void test_parsed_source() {
  DmaArena arena;
  {
    ShaderBinary out(arena);
    gcn::TgsiShader storage(arena);
    ShaderError error = ShaderError::TooLarge;
    ShaderSource source;
    // Text: parsed into the caller's storage.
    source.stage = ShaderBackendStage::Vertex;
    source.text = kVertex;
    const gcn::TgsiShader* program = shader_parsed_source(arena, source, storage, out, &error);
    CHECK(program == &storage && error == ShaderError::None && !program->fragment && program->inputs == 2 && program->outputs == 3 && program->instructions.count() == 6);
    // A program the caller parsed already is used as it is, and the text is not looked at.
    gcn::TgsiShader parsed(arena);
    const char* message = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, kFragment, &parsed, &message, &line));
    gcn::TgsiShader unused(arena);
    source.stage = ShaderBackendStage::Fragment;
    source.text = "this is not TGSI";
    source.parsed = &parsed;
    program = shader_parsed_source(arena, source, unused, out, &error);
    CHECK(program == &parsed && error == ShaderError::None && unused.instructions.count() == 0);
    // The stage must be the program's: a fragment program is only for the fragment stage, everything else is "not fragment".
    for (const ShaderBackendStage stage : {ShaderBackendStage::Vertex, ShaderBackendStage::Compute, ShaderBackendStage::Geometry, ShaderBackendStage::Hull, ShaderBackendStage::Domain}) {
      source.stage = stage;
      error = ShaderError::None;
      out.message = "";
      CHECK(shader_parsed_source(arena, source, unused, out, &error) == nullptr && error == ShaderError::BadArgument && StringView(out.message).equals("the program is of another stage"));
    }
    source = ShaderSource();
    source.stage = ShaderBackendStage::Fragment;
    source.text = kVertex;
    gcn::TgsiShader other(arena);
    CHECK(shader_parsed_source(arena, source, other, out, &error) == nullptr && error == ShaderError::BadArgument);
    // Neither text nor program.
    source = ShaderSource();
    out.message = "";
    gcn::TgsiShader nothing(arena);
    CHECK(shader_parsed_source(arena, source, nothing, out, &error) == nullptr && error == ShaderError::BadArgument && StringView(out.message).equals("no program"));
    // Text that does not parse: the parser's message and line are passed on.
    source.text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: FROB OUT[0], IN[0]\n  1: END\n";
    out.message = "";
    out.line = 0;
    gcn::TgsiShader broken(arena);
    CHECK(shader_parsed_source(arena, source, broken, out, &error) == nullptr && error == ShaderError::Parse && out.message != nullptr && out.message[0] != 0 && out.line == 4);
    // Truncated text, cut at every length: a program or an error, never a crash (the buffer ends exactly at the cut, so a read past it is caught).
    const uint64_t length = strlen(kVertex);
    uint32_t parsed_ok = 0;
    for (uint64_t cut = 0; cut < length; ++cut) {
      const std::string piece(kVertex, cut);
      ShaderSource part;
      part.text = StringView(piece.data(), piece.size());
      gcn::TgsiShader scratch(arena);
      ShaderBinary result(arena);
      ShaderError e = ShaderError::None;
      const gcn::TgsiShader* got = shader_parsed_source(arena, part, scratch, result, &e);
      CHECK((got != nullptr) == (e == ShaderError::None) && (got == nullptr || got == &scratch));
      CHECK(got != nullptr || e == ShaderError::Parse || e == ShaderError::BadArgument);
      parsed_ok += got != nullptr;
    }
    CHECK(parsed_ok < length);
  }
  CHECK(arena.live_heap_allocations() == 0);
}

void test_backend() {
  DmaArena arena;
  {
    ToyBackend toy(arena);
    const IShaderBackend& backend = toy;
    CHECK(StringView(backend.name()).equals("Toy ISA 1") && backend.supports(ShaderBackendStage::Vertex) && backend.supports(ShaderBackendStage::Fragment) &&
          !backend.supports(ShaderBackendStage::Compute) && !backend.supports(ShaderBackendStage::Geometry) && !backend.supports(ShaderBackendStage::Hull) &&
          !backend.supports(ShaderBackendStage::Domain));

    // A vertex program: the code is the words the backend produced, little-endian, with the end sequence; the metadata says what the device needs.
    ShaderBinary vertex(arena);
    ShaderSource source;
    source.stage = ShaderBackendStage::Vertex;
    source.text = kVertex;
    ShaderOptions options;
    options.target_revision = 42;
    CHECK(backend.compile(source, options, vertex) == ShaderError::None);
    const ShaderMetadata& vm = vertex.metadata;
    CHECK(vertex.code.size() == 6 * 4 + 8 && vm.code_bytes == vertex.code.size() && vm.code_alignment == 8 && vm.stage == ShaderBackendStage::Vertex);
    CHECK(word_at(vertex.code.view(), 0) == (static_cast<uint32_t>(gcn::TgsiOp::Mul) | 0u << 8 | 0xFu << 24) &&
          word_at(vertex.code.view(), 4) == (static_cast<uint32_t>(gcn::TgsiOp::Mov) | 2u << 8 | 0xFu << 24) &&
          word_at(vertex.code.view(), 5) == (static_cast<uint32_t>(gcn::TgsiOp::End) | 0xFu << 24));
    CHECK(word_at(vertex.code.view(), 6) == 0xDEADBEEF && word_at(vertex.code.view(), 7) == 0x00C0FFEE);
    CHECK(vm.input_count == 2 && vm.output_count == 3 && vm.attributes_used == 0x3 && vm.samplers_used == 0 && vm.constant_rows == 4 && vm.vector_registers == 1 && vm.scalar_registers == 0);
    CHECK(vm.outputs[0].semantic == gcn::TgsiSemantic::Position && vm.outputs[0].location == ShaderLink::kNoLocation && vm.outputs[1].semantic == gcn::TgsiSemantic::Generic &&
          vm.outputs[1].semantic_index == 0 && vm.outputs[1].location == 0 && vm.outputs[2].semantic_index == 3 && vm.outputs[2].location == 1);
    CHECK(vm.inputs[0].location == 0 && vm.inputs[1].location == 1 && vm.inputs[2].location == ShaderLink::kNoLocation && vm.color_outputs == 0 && !vm.discards && !vm.writes_depth);
    CHECK(vm.target[kTargetInstructionCount] == 6 && vm.target[kTargetRevision] == 42 && vm.target[kTargetColorTargets] == 1 && vm.target[3] == 0);
    // The uniform stream, in the order the code reads it: CONST[0].x, CONST[1].y, CONST[3].x, then the literal.
    CHECK(vm.uniform_count == 4 && vertex.uniforms.count() == 4);
    if (vertex.uniforms.count() == 4) {
      const ArrayView<const ShaderUniform> u = static_cast<const List<ShaderUniform>&>(vertex.uniforms).view();
      CHECK(u[0].kind == ShaderUniform::Kind::Constant && u[0].index == 0 && u[0].component == 0 && u[1].index == 1 && u[1].component == 1 && u[2].index == 3 && u[2].component == 0);
      CHECK(u[3].kind == ShaderUniform::Kind::Literal && u[3].bits == 0x3F800000);
    }
    CHECK(vertex.message[0] == 0 && vertex.line == 0);

    // A fragment program; options change the result (a piece without the end sequence; colour written to every target; depth).
    ShaderBinary fragment(arena);
    source.stage = ShaderBackendStage::Fragment;
    source.text = kFragment;
    options = ShaderOptions();
    options.standalone = false;
    options.write_depth = true;
    options.color_targets = 4;
    CHECK(backend.compile(source, options, fragment) == ShaderError::None);
    CHECK(fragment.code.size() == 8 && fragment.metadata.stage == ShaderBackendStage::Fragment && fragment.metadata.color_outputs == 0x1 && fragment.metadata.writes_depth &&
          fragment.metadata.uniform_count == 0 && fragment.uniforms.count() == 0 && fragment.metadata.inputs[0].semantic == gcn::TgsiSemantic::Generic &&
          fragment.metadata.target[kTargetColorTargets] == 4);
    const std::string all = std::string("FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n") + (kFragment + 5);
    source.text = StringView(all.data(), all.size());
    const ShaderError all_error = backend.compile(source, options, fragment);
    CHECK(all_error == ShaderError::None && fragment.metadata.color_outputs == 0xF);
    // The same program handed over parsed gives the same code; `out` is reused from a larger result without leftovers.
    gcn::TgsiShader parsed(arena);
    const char* message = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, kFragment, &parsed, &message, &line));
    ShaderSource by_program;
    by_program.stage = ShaderBackendStage::Fragment;
    by_program.parsed = &parsed;
    ShaderBinary reused(arena);
    source.stage = ShaderBackendStage::Vertex;
    source.text = kVertex;
    CHECK(backend.compile(source, ShaderOptions(), reused) == ShaderError::None && reused.code.size() == 32);
    CHECK(backend.compile(by_program, options, reused) == ShaderError::None && reused.code.size() == 8 && reused.uniforms.count() == 0 && reused.metadata.constant_rows == 0 &&
          reused.metadata.attributes_used == 0x1 && reused.code.view().equals(fragment.code.view().first(8)));

    // Every error, each with its message.
    ShaderBinary bad(arena);
    ShaderSource wrong;
    wrong.stage = ShaderBackendStage::Compute;                                  // a stage the backend does not have
    wrong.text = kVertex;
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::BadArgument && StringView(bad.message).equals("the Toy ISA has no such stage"));
    wrong.stage = ShaderBackendStage::Vertex;                                   // nothing to compile
    wrong.text = StringView();
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::BadArgument && StringView(bad.message).equals("no program"));
    wrong.text = kFragment;                                                     // a program of the other stage
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::BadArgument && StringView(bad.message).equals("the program is of another stage"));
    wrong.text = "VERT\nDCL OUT[0], POSITION\n  0: MOV OUT[0], NOWHERE[0]\n  1: END\n";
    bad.line = 0;
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::Parse && bad.message[0] != 0 && bad.line == 3);
    wrong.stage = ShaderBackendStage::Fragment;                                 // well-formed, but not for this hardware: the message and the line of the instruction
    wrong.text = kTexFragment;
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::Unsupported && StringView(bad.message).equals("the Toy ISA cannot sample textures") && bad.line == 7);
    ShaderOptions tight;                                                        // the caller's limit
    tight.max_code_bytes = 31;
    wrong.stage = ShaderBackendStage::Vertex;
    wrong.text = kVertex;
    CHECK(backend.compile(wrong, tight, bad) == ShaderError::TooLarge && StringView(bad.message).equals("the code does not fit"));
    tight.max_code_bytes = 32;
    CHECK(backend.compile(wrong, tight, bad) == ShaderError::None && bad.code.size() == 32);
    std::string big = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n";                // the hardware's limit
    for (uint32_t i = 0; i < 64; ++i) big += "  " + std::to_string(i) + ": MOV OUT[0], IN[0]\n";
    big += "  64: END\n";
    wrong.text = StringView(big.data(), big.size());
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::TooLarge && StringView(bad.message).equals("more than 64 instructions"));
    // No memory, at every allocation the compile makes: OutOfMemory (or a parse that could not finish), never a crash, and it works again afterwards.
    wrong.text = kVertex;
    uint32_t failures = 0;
    for (uint32_t n = 0; n < 64; ++n) {
      ShaderBinary scratch(arena);
      arena.fail_after(n);
      const ShaderError e = backend.compile(wrong, ShaderOptions(), scratch);
      arena.clear_failures();
      if (e == ShaderError::None) {
        CHECK(scratch.code.size() == 32 && scratch.metadata.uniform_count == 4);
        break;
      }
      ++failures;
      CHECK(e == ShaderError::OutOfMemory || e == ShaderError::Parse);
    }
    CHECK(failures > 0 && failures < 64);
    CHECK(backend.compile(wrong, ShaderOptions(), bad) == ShaderError::None);
  }
  CHECK(arena.live_heap_allocations() == 0 && arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_names();
  test_append_words();
  test_parsed_source();
  test_backend();
  if (g_failed) {
    printf("GpuShaderBackendTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("GpuShaderBackendTest: all passed\n");
  return 0;
}
