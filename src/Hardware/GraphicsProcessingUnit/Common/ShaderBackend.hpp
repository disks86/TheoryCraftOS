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

// The contract between a hardware render backend (a graphics::IGraphicsDevice for one GPU family) and that family's shader compiler: what goes in, what comes
// out. Every backend is handed the same program: TGSI text (graphics::ShaderModuleDesc::tgsi; the dialect is described in AMD/Gcn/TgsiParse.hpp, which also
// parses it into gcn::TgsiShader, the form compilers work on). What comes out is the family's machine code as bytes, ready to be copied into GPU memory, and the
// facts the device needs to program the registers around it. A shader ISA unit implements IShaderBackend; its device family units call it and read only
// ShaderMetadata and the words the backend documents in ShaderMetadata::target.
//
// The existing compilers fit without change: gcn::compile_tgsi and rdna3::compile_tgsi take ShaderSource::parsed and their Code's words become ShaderBinary::code;
// hardware::v3d_shader::compile_tgsi_alu takes ShaderSource::text and its 64-bit instructions become the code. Nothing here computes in floating point (the
// AArch64 kernel is built without it): immediates stay bit patterns.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware::gpu {

enum class ShaderBackendStage : uint8_t { Vertex, Fragment, Compute, Geometry, Hull, Domain };

enum class ShaderError : uint8_t {
  None,
  Parse,         // the text is not TGSI of the dialect (ShaderBinary::message and line say where)
  Unsupported,   // well-formed, but uses something this backend or this stage cannot express (message says what); the device falls back to the CPU renderer
  TooLarge,      // more registers, constants, instructions or code than the hardware (or ShaderOptions::max_code_bytes) allows
  OutOfMemory,
  BadArgument,   // a stage the backend does not have, no text and no parsed program, a parsed program of the other stage
};

inline const char* shader_error_name(ShaderError e) {
  static constexpr const char* kNames[] = {"none", "parse error", "unsupported", "too large", "out of memory", "bad argument"};
  return kNames[static_cast<uint8_t>(e) < 6 ? static_cast<uint8_t>(e) : 5];
}

// What the pipeline fixes about a shader, as far as it changes the code.
struct ShaderOptions {
  uint32_t color_targets = 1;       // fragment: the render targets bound (COLOR[0] with FS_COLOR0_WRITES_ALL_CBUFS is written to each)
  bool write_depth = false;         // fragment: the pipeline writes depth, where the hardware wants the shader to do it (V3D's TLB epilogue)
  bool standalone = true;           // append the family's end-of-program sequence; false for a piece another program is appended to
  uint32_t max_code_bytes = 0;      // 0: only the hardware's limit
  uint32_t target_revision = 0;     // the backend's own number for the generation or core revision to encode for (0: its oldest)
};

struct ShaderSource {
  ShaderBackendStage stage = ShaderBackendStage::Vertex;
  StringView text;                              // the TGSI text
  const gcn::TgsiShader* parsed = nullptr;      // the same program parsed, when the caller has it already (else the backend parses `text`)
};

// One input or output of the program, by the TGSI register it is and the place the machine code reads or writes it (the backend's numbering: a parameter
// export, an attribute slot, a varying index, a VPM row). kNoLocation: declared but unused, or not a linked value (the position, a system value).
struct ShaderLink {
  static constexpr uint16_t kNoLocation = 0xFFFF;
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::None;
  uint8_t semantic_index = 0;
  bool flat = false;
  uint16_t location = kNoLocation;
};

// A value the device must supply in the family's uniform stream, in order, for backends that do not read the constant block through an address
// (V3D's uniform FIFO): one 32-bit word each, taken from the constant block, or fixed.
struct ShaderUniform {
  enum class Kind : uint8_t { Constant, Literal, Target };   // Constant: CONST[index].component; Literal: `bits`; Target: a backend-defined word (`bits` says which)
  Kind kind = Kind::Literal;
  uint8_t component = 0;
  uint16_t index = 0;
  uint32_t bits = 0;
};

struct ShaderMetadata {
  static constexpr uint32_t kMaxInputs = gcn::TgsiShader::kMaxInputs, kMaxOutputs = gcn::TgsiShader::kMaxOutputs, kMaxUniforms = 512, kTargetWords = 32;
  ShaderBackendStage stage = ShaderBackendStage::Vertex;
  uint32_t code_bytes = 0;
  uint32_t code_alignment = 4;            // of the code in GPU memory, in bytes
  uint32_t input_count = 0, output_count = 0;
  ShaderLink inputs[kMaxInputs];
  ShaderLink outputs[kMaxOutputs];
  uint32_t attributes_used = 0;           // vertex: bit i when IN[i] is fetched
  uint32_t samplers_used = 0;             // bit i when SAMP[i] is sampled
  uint32_t color_outputs = 0;             // fragment: the colours written
  uint32_t constant_rows = 0;             // rows of four 32-bit values of the constant block read (the highest + 1)
  uint32_t uniform_count = 0;             // entries of ShaderBinary::uniforms (0 for backends that read the constant block by address)
  uint32_t scalar_registers = 0, vector_registers = 0;   // what the family's resource registers count (0 where it has no such split)
  bool discards = false;                  // fragment: may kill the pixel
  bool writes_depth = false;
  // Register values and counts only this family has (SPI_PS_INPUT_ENA, a thread payload layout, a TLB configuration count ...). The ISA unit's header names
  // each word; the family units read them through those names.
  uint32_t target[kTargetWords] = {};
};

struct ShaderBinary {
  explicit ShaderBinary(allocators::IAllocator& allocator) : code(allocator), uniforms(allocator) {}
  ByteBuffer code;                  // machine code, little-endian, exactly as it goes into GPU memory
  List<ShaderUniform> uniforms;
  ShaderMetadata metadata;
  const char* message = "";         // a static text for ShaderError::Parse / Unsupported / TooLarge
  uint32_t line = 0;                // the line of the TGSI text it refers to (0: none)
};

class IShaderBackend {
 public:
  // The instruction set and generation ("GCN3 (GFX8)", "V3D 4.2 QPU", "ir3 a6xx").
  virtual const char* name() const = 0;
  virtual bool supports(ShaderBackendStage stage) const = 0;
  // Compiles `source`. On ShaderError::None `out` holds the code and its metadata; on anything else `out.message` says why and the rest of `out` is unspecified.
  // Reentrant: no state is kept between calls, so several threads may compile at once with their own `out`.
  [[nodiscard]] virtual ShaderError compile(const ShaderSource& source, const ShaderOptions& options, ShaderBinary& out) const = 0;

 protected:
  constexpr IShaderBackend() = default;
  ~IShaderBackend() = default;
};

// For backends that work on the parsed form: `source.parsed`, or `source.text` parsed into `storage`. Null with `out` filled in when neither can be had.
[[nodiscard]] inline const gcn::TgsiShader* shader_parsed_source(allocators::IAllocator& allocator, const ShaderSource& source, gcn::TgsiShader& storage, ShaderBinary& out,
                                                                 ShaderError* error) {
  *error = ShaderError::None;
  const gcn::TgsiShader* program = source.parsed;
  if (!program) {
    if (source.text.empty()) [[unlikely]] {
      *error = ShaderError::BadArgument;
      out.message = "no program";
      return nullptr;
    }
    if (!gcn::parse_tgsi(allocator, source.text, &storage, &out.message, &out.line)) [[unlikely]] {
      *error = ShaderError::Parse;
      return nullptr;
    }
    program = &storage;
  }
  if (program->fragment != (source.stage == ShaderBackendStage::Fragment)) [[unlikely]] {
    *error = ShaderError::BadArgument;
    out.message = "the program is of another stage";
    return nullptr;
  }
  return program;
}

// Appends 32-bit or 64-bit instruction words to the code as the little-endian bytes GPU memory holds. False when memory ran out.
[[nodiscard]] inline bool shader_append_words(ByteBuffer& code, ArrayView<const uint32_t> words) {
  for (const uint32_t w : words)
    if (!code.put32(w)) [[unlikely]] return false;
  return true;
}
[[nodiscard]] inline bool shader_append_words(ByteBuffer& code, ArrayView<const uint64_t> words) {
  for (const uint64_t w : words)
    if (!code.put32(static_cast<uint32_t>(w)) || !code.put32(static_cast<uint32_t>(w >> 32))) [[unlikely]] return false;
  return true;
}

}  // namespace hardware::gpu
