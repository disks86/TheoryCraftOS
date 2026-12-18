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

#include "Graphics/Graphics3D/Gfx11/Gfx11DrawOffload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdImageHeap.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"

namespace graphics {

Gfx11DrawOffload::Gfx11DrawOffload(allocators::IAllocator& allocator, hardware::AmdGfx11Rings& rings, const hardware::AmdImageHeap* images)
    : allocator_(allocator), rings_(rings), images_(images), programs_(allocator), scratch_(allocator) {
  constants_ = allocate_view<float>(allocator, kMaxPushConstantBytes / 4);
}

Gfx11DrawOffload::~Gfx11DrawOffload() { release_view(allocator_, constants_); }

SharedPointer<gfx11::Program> Gfx11DrawOffload::program_for(const OffloadDraw& d) {
  if (const SharedPointer<gfx11::Program>* kept = programs_.find(d.pipeline)) return *kept;
  // (first seen: compiled and linked once; a pipeline the engine does not draw is remembered as such, so it is not compiled again)
  SharedPointer<gfx11::Program> program;
  {
    gfx11::Stage vs(allocator_), fs(allocator_);
    SharedPointer<gfx11::Program> made = SharedPointer<gfx11::Program>::make(allocator_, allocator_);
    if (made && gfx11::compile_stage(allocator_, d.vertex_tgsi, ShaderStage::Vertex, &vs) && gfx11::compile_stage(allocator_, d.fragment_tgsi, ShaderStage::Fragment, &fs) &&
        gfx11::link_program(allocator_, vs, fs, *d.desc, made.get()))
      program = made;
  }
  if (!program) ++counts_.pipelines_refused;
  // (if the table has no room, the pipeline is compiled again at its next draw: slower, not wrong)
  (void)programs_.put(d.pipeline, program);
  return program;
}

bool Gfx11DrawOffload::draw(const OffloadDraw& d) {
  kernel::ScopedMutex g(lock_);
  if (!d.pipeline || !d.desc || !d.vertex_tgsi || !d.fragment_tgsi) [[unlikely]] return decline("an offer without its pipeline");
  if (d.target_count > hardware::kGfx11MaxTargets) return decline("more colour targets than the engine has");
  const SharedPointer<gfx11::Program> program = program_for(d);
  if (!program) return decline("a pipeline the engine does not draw");
  gfx11::DrawInput in;
  in.target_count = d.target_count;
  in.width = d.width;
  in.height = d.height;
  for (uint32_t n = 0; n < d.target_count; ++n) {
    in.targets[n] = d.targets[n].pixels;
    in.target_rgba[n] = d.targets[n].rgba;
    in.target_address[n] = engine_address(words_as_bytes(ArrayView<const uint32_t>(d.targets[n].pixels.data(), d.targets[n].pixels.size())));
  }
  in.viewport = d.viewport;
  in.scissor = d.scissor;
  for (uint32_t slot = 0; slot < kMaxVertexBuffers; ++slot) in.streams[slot] = d.streams[slot];
  in.indices = d.indices;
  in.index_type = d.index_type;
  in.indexed = d.indexed;
  in.count = d.count;
  in.first = d.first;
  in.base_vertex = d.base_vertex;
  // (the constants as rows of four floats: the CPU renderer's bytes are little-endian 32-bit values, copied out so no cast meets their alignment)
  if (d.constants.size() % 16 != 0 || d.constants.size() / 4 > constants_.size()) [[unlikely]] return decline("constants that are not whole rows");
  {
    ByteReader r(d.constants);
    const uint64_t words = d.constants.size() / 4;
    for (uint64_t k = 0; k < words; ++k) constants_[k] = __builtin_bit_cast(float, r.le32());
    in.constants = ArrayView<const float>(constants_.data(), words);
  }
  for (uint32_t u = 0; u < d.desc->texture_count && u < rdna3::abi::kMaxSamplers && u < kMaxTextureUnits; ++u) {
    in.textures[u].pixels = d.textures[u].pixels;
    in.textures[u].width = d.textures[u].width;
    in.textures[u].height = d.textures[u].height;
    in.textures[u].rgba = d.textures[u].rgba;
    in.textures[u].address = engine_address(words_as_bytes(d.textures[u].pixels));
    in.textures[u].sampler = d.textures[u].sampler;
  }
  // (a texture unit beyond the engine's: the shader cannot sample it, link_program refused the pipeline if it did)
  // (nothing would change, but the CPU still checks every vertex the draw reaches: a draw past its buffers fails the submit there)
  if (d.scissor.width == 0 || d.scissor.height == 0) return decline("an empty scissor");
  if (const char* why = gfx11::run_draw(rings_, scratch_, *program, in)) return decline(why);
  ++counts_.drawn;
  return true;
}

uint64_t Gfx11DrawOffload::engine_address(ConstByteView pixels) const {
  if (!images_) return 0;
  const Optional<uint64_t> at = images_->gpu_address(pixels);
  return at ? *at : 0;
}

void Gfx11DrawOffload::forget_pipeline(const IPipeline* pipeline) {
  kernel::ScopedMutex g(lock_);
  (void)programs_.remove(pipeline);
}

Gfx11DrawOffload::Counts Gfx11DrawOffload::counts() {
  kernel::ScopedMutex g(lock_);
  return counts_;
}

const char* Gfx11DrawOffload::last_decline() {
  kernel::ScopedMutex g(lock_);
  return last_decline_;
}

}  // namespace graphics
