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

// State records the control streams point at:
//   - PPP state records (Agx.md 11.1): a header whose bits say which words follow, in a fixed order; the size in the PPP state block
//     must equal the record's length exactly. agx_ppp_write builds one, agx_ppp_read parses one (refusing anything but an exact size).
//   - USC word blocks (11.2): tagged 8/6/4/2-byte records that bind resources and name the code, ending with Preshader or No preshader.
//     AgxUscBuilder writes them in Mesa's order and refuses any other order; agx_walk_usc parses one.
//   - Coefficient binding tables (11.5): a header and one binding per contiguous range.
//   - The rasterisation constants and value conversions of 11.1 and 11.6 (line width, region clip, merge factors, sample positions).
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "AgxStructures.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxMaxViewports = 16;

// ---------------------------------------------------------------------------------------------------------------- PPP (11.1)

struct AgxPppState {
  bool has_fragment_control = false, has_fragment_control_2 = false;
  cs::FragmentControl fragment_control, fragment_control_2;
  bool has_front_face = false, has_front_face_2 = false, has_front_stencil = false;
  cs::FragmentFace front_face;
  cs::FragmentFace2 front_face_2;
  cs::FragmentStencil front_stencil;
  bool has_back_face = false, has_back_face_2 = false, has_back_stencil = false;
  cs::FragmentFace back_face;
  cs::FragmentFace2 back_face_2;
  cs::FragmentStencil back_stencil;
  bool has_depth_bias_scissor = false;
  cs::DepthBiasScissor depth_bias_scissor;
  // Region clips and viewports share the header's viewport count (1..16).
  uint32_t viewport_count = 1;
  bool has_region_clip = false;
  cs::RegionClip region_clip[kAgxMaxViewports];
  bool has_viewport = false;
  cs::Viewport viewport[kAgxMaxViewports];
  bool has_w_clamp = false;
  uint32_t w_clamp = 0;                       // fp32 bits
  bool has_output_select = false;
  cs::OutputSelect output_select;
  bool has_varying_counts_32 = false, has_varying_counts_16 = false;
  cs::VaryingCounts varying_counts_32, varying_counts_16;
  bool has_cull = false, has_cull_2 = false;
  cs::Cull cull;
  cs::Cull2 cull_2;
  bool has_fragment_shader = false;
  cs::FragmentShaderWord0 fragment_shader_0;
  cs::FragmentShaderWord1 fragment_shader_1;
  cs::FragmentShaderWord2 fragment_shader_2;
  cs::FragmentShaderWord3 fragment_shader_3;
  bool has_occlusion_query = false, has_occlusion_query_2 = false;
  cs::FragmentOcclusionQuery occlusion_query;
  cs::FragmentOcclusionQuery2 occlusion_query_2;
  bool has_output_unknown = false;
  bool has_output_size = false;
  uint32_t output_size = 0;
  bool has_varying_word_2 = false;
};

// The record's length in bytes (Invalid for a viewport count outside 1..16 when region clips or viewports are present).
[[nodiscard]] Status agx_ppp_bytes(const AgxPppState& state, uint32_t* bytes);
// Writes the record; `words` receives its size in 32-bit words (the PPP state block's Size field).
[[nodiscard]] Status agx_ppp_write(const AgxPppState& state, ByteView out, uint32_t* words);
// Parses a record of exactly `record.size()` bytes.
[[nodiscard]] Status agx_ppp_read(ConstByteView record, AgxPppState* out);
// The record Mesa emits at the start of every render control stream: W clamp 1e-10, Occlusion query 2, Output unknown and Varying word 2
// zero (header 0x1601_0000).
AgxPppState agx_ppp_initial();
inline constexpr uint32_t kAgxPppInitialHeader = 0x16010000;
inline constexpr uint32_t kAgxWClampDefault = 0x2edbe6ff;   // 1e-10

// ---------------------------------------------------------------------------------------------------------------- 11.1 and 11.6 values

// Line width in 1/16 pixel: min(trunc(width x 16) - 1, 255). Zero is refused.
[[nodiscard]] bool agx_line_width(uint32_t sixteenths, uint32_t* out);
// A region clip for pixels [min, max) in 32-pixel units (min floor, max ceil, at least 1).
[[nodiscard]] bool agx_region_clip(uint32_t min_x, uint32_t max_x, uint32_t min_y, uint32_t max_y, cs::RegionClip* out);
// isp_merge_upper_x/y: fp32 bits of 1.732051 / size (both Mesa drivers divide; Agx.md 16).
uint32_t agx_merge_upper(uint32_t size);
inline constexpr uint64_t kAgxSamplePositions1x = 0x88, kAgxSamplePositions2x = 0x44cc, kAgxSamplePositions4x = 0xeaa26e26;
inline constexpr uint32_t kAgxPppControl = 0x202;   // W clamp enabled, fixed-point format 1
[[nodiscard]] bool agx_sample_positions(uint32_t samples, uint64_t* out);

// ---------------------------------------------------------------------------------------------------------------- USC word blocks (11.2)

enum class AgxUscKind : uint8_t { Vertex, Fragment, Compute, BackgroundOrEndOfTile, Internal };

class AgxUscBuilder {
 public:
  explicit AgxUscBuilder(ByteView out) : out_(out) {}

  // Uniform registers `start` (0..511, in 16-bit units) from `address` (4-byte aligned, below 2^40), `halves` 1..64. Registers 256 and up
  // use the Uniform high record.
  [[nodiscard]] Status uniform(uint32_t start, uint32_t halves, uint64_t address);
  // `count` descriptors (1..127) from `address` (8-byte aligned, below 2^39) into state registers from `start` (0..255).
  [[nodiscard]] Status texture(uint32_t start, uint32_t count, uint64_t address);
  [[nodiscard]] Status sampler(uint32_t start, uint32_t count, uint64_t address);
  [[nodiscard]] Status shared(const cs::USCShared& shared);
  // The main program's 32-bit USC offset; Unk 2 = 2 for fragment programs, 3 for the others (11.2).
  [[nodiscard]] Status shader(AgxUscKind kind, uint32_t code, bool loads_varyings);
  // General registers in halves (0..256, units of 8), the scratch bucket (0..15); linked API shaders set Unk 1 (fragment) and Unk 4.
  [[nodiscard]] Status registers(AgxUscKind kind, uint32_t halves, uint32_t spill_bucket, bool linked_api_shader);
  [[nodiscard]] Status fragment_properties(bool writes_sample_mask);
  // Ends the block with a Preshader (code != 0) or No preshader record.
  [[nodiscard]] Status finish(uint32_t preshader_code, uint32_t* bytes);

  Status status() const { return status_; }

 private:
  // Mesa's order (11.2): uniforms, textures, samplers, shared, shader, registers, fragment properties, then the end record.
  enum Stage : uint8_t { kUniforms, kTextures, kSamplers, kShared, kShader, kRegisters, kProperties, kDone };
  [[nodiscard]] Status advance(Stage stage);
  template <class S>
  [[nodiscard]] Status put(const S& record);
  Status fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
    return status_;
  }

  ByteView out_;
  uint32_t used_ = 0;
  Stage stage_ = kUniforms;
  bool has_shader_ = false;
  bool has_properties_ = false;
  bool finished_ = false;
  Status status_ = Status::Ok;
};

// The Shared record for a program without local memory, with `bytes` of local memory, and for a compute image block (11.2).
cs::USCShared agx_usc_shared_none();
[[nodiscard]] bool agx_usc_shared_local(uint32_t bytes, cs::USCShared* out);
[[nodiscard]] bool agx_usc_shared_image_block(uint32_t bytes_per_thread, cs::USCShared* out);
// The scratch size bucket of 10.7: 0 for none, else 1 + ceil(log2(ceil(dwords / 8))) capped at 15.
uint32_t agx_scratch_bucket(uint32_t dwords_per_thread);

enum class AgxUscRecord : uint8_t { Uniform, UniformHigh, Texture, Sampler, Shared, Shader, Registers, FragmentProperties, Preshader, NoPreshader };
struct AgxUscEntry {
  AgxUscRecord kind;
  uint32_t offset;
  uint32_t bytes;
};
// Walks a USC word block (refusing unknown tags, truncation and a block without an end record); visit(const AgxUscEntry&, ConstByteView).
[[nodiscard]] Status agx_walk_usc_impl(ConstByteView block, bool (*visit)(void* context, const AgxUscEntry& entry, ConstByteView record),
                                       void* context, uint32_t* bytes);
template <class Visit>
[[nodiscard]] Status agx_walk_usc(ConstByteView block, Visit&& visit, uint32_t* bytes) {
  auto* target = &visit;
  using Target = decltype(target);
  return agx_walk_usc_impl(
      block, [](void* context, const AgxUscEntry& entry, ConstByteView record) { return (*static_cast<Target>(context))(entry, record); },
      target, bytes);
}

// ---------------------------------------------------------------------------------------------------------------- coefficient bindings (11.5)

struct AgxCoefficientBinding {
  uint32_t components = 1;                   // 1..4
  cs::ShadeModel shade = cs::ShadeModel::kPerspective;
  cs::CoefficientSource source = cs::CoefficientSource::kVarying;
  uint32_t base_slot = 0;
  uint32_t base_register = 0;
};
// Writes the header and the bindings; `slots32` counts W (at least 1). Returns the bytes written through `bytes`.
[[nodiscard]] Status agx_write_cf_bindings(uint32_t slots32, uint32_t coefficient_registers, ArrayView<const AgxCoefficientBinding> bindings,
                                           ByteView out, uint32_t* bytes);

}  // namespace hardware::agx
