/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// What GL reports of the installed adapter (docs/OpenGLOnDxgkrnl.md section 7): the desktop version, limits and the capability flags the extension
// list is filtered by. The values come from the accelerator's adapter_caps() (DxgAccelerator: the dxgk::AdapterCaps and DeviceFeature bits of its
// adapter); without one (or with none described) the CPU renderer's full GL 3.3 capabilities apply.
#pragma once
#include <stdint.h>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "WebGl/Accelerator.hpp"

namespace opengl {

inline const char* desktop_glsl_version(uint32_t major, uint32_t minor) {
  if (major == 3 && minor == 3) return "3.30";
  if (major == 3 && minor == 2) return "1.50";
  if (major == 3 && minor == 1) return "1.40";
  if (major == 3 && minor == 0) return "1.30";
  return "1.20";
}

inline const char* desktop_version_string(uint32_t major, uint32_t minor) {
  if (major == 3 && minor == 3) return "3.3.0 Compatibility Profile TheoryCraftOS";
  if (major == 3 && minor == 2) return "3.2.0 Compatibility Profile TheoryCraftOS";
  if (major == 3 && minor == 1) return "3.1.0 Compatibility Profile TheoryCraftOS";
  if (major == 3 && minor == 0) return "3.0.0 Compatibility Profile TheoryCraftOS";
  return "2.1.0 Compatibility Profile TheoryCraftOS";
}

struct GlReport {
  uint32_t major = 3, minor = 3;
  uint32_t texture_units = 16, vertex_attribs = 16, varying_components = 64;
  uint32_t uniform_components = 960 * 4, uniform_block_size = 960 * 16;
  uint32_t texture_size = 16384, max_draw_buffers = 8, max_samples = 4, max_anisotropy = 16;
  uint32_t texture_buffer_size = 65536;
  bool geometry = true, tessellation = true, instancing = true, integer_formats = true, srgb_formats = true, multiple_targets = true;
  bool stream_output = true, occlusion_queries = true, float_formats = true, layered_textures = true, point_size = true;
  bool sampler_state = true, independent_blend = true, provoking_last = true, viewports = true, texel_buffers = true;
  bool texture_levels = true, stencil = true, constant_storage = true;

  // A word that changes whenever the extension list can change (used to cache GL_EXTENSIONS).
  uint64_t extension_key() const {
    uint64_t k = uint64_t{texture_units >= 2};
    const bool flags[] = {geometry,          tessellation,     instancing,        integer_formats, srgb_formats, multiple_targets,
                          stream_output,     occlusion_queries, float_formats,    layered_textures, point_size,  sampler_state,
                          independent_blend, provoking_last,  viewports,         texel_buffers,   texture_levels, stencil,
                          constant_storage};
    for (uint32_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i)
      if (flags[i]) k |= uint64_t{1} << (i + 1);
    if (max_anisotropy > 1) k |= uint64_t{1} << 32;
    return k;
  }
};

inline GlReport gl_report(const webgl::IAccelerator* acc) {
  if (!acc) return GlReport();
  webgl::AccelCaps caps;
  if (!acc->adapter_caps(&caps)) return GlReport();
  const auto clamp = [](uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : (v > hi ? hi : v); };
  const uint32_t f = caps.features, f2 = caps.features2, f3 = caps.features3;
  GlReport r;
  r.texture_units = clamp(caps.max_texture_units, 1, 16);
  r.vertex_attribs = clamp(caps.max_vertex_attributes, 1, 16);
  r.varying_components = clamp(caps.max_varyings, 1, 16) * 4;
  uint32_t rows = caps.max_push_constant_bytes / 16;
  if (rows > 960) rows = 960;
  r.uniform_components = (rows < 1 ? 1 : rows) * 4;
  r.uniform_block_size = (rows < 1 ? 1 : rows) * 16;
  r.texture_size = clamp(caps.max_texture_dimension, 1, 16384);
  r.max_draw_buffers = clamp(caps.max_color_targets, 1, 8);
  uint32_t samples = 1;
  if ((f & graphics::kFeatureMultisample) != 0) {
    if ((caps.sample_counts & (1u << 4)) != 0) samples = 4;
    else if ((caps.sample_counts & (1u << 2)) != 0) samples = 2;
  }
  r.max_samples = samples;
  r.geometry = (f & graphics::kFeatureGeometryShaders) != 0;
  r.tessellation = (f & graphics::kFeatureTessellation) != 0;
  r.instancing = (f & graphics::kFeatureInstancing) != 0 && caps.max_vertex_buffers >= 2;
  r.integer_formats = (f & graphics::kFeatureIntegerFormats) != 0;
  r.srgb_formats = (f & graphics::kFeatureSrgbFormats) != 0;
  r.multiple_targets = (f & graphics::kFeatureMultipleTargets) != 0 && caps.max_color_targets >= 2;
  r.stream_output = (f & graphics::kFeatureStreamOutput) != 0;
  r.occlusion_queries = (f & graphics::kFeatureOcclusionQueries) != 0;
  r.constant_storage = (f3 & graphics::kFeature3BoundConstantBuffers) != 0 && rows >= 256;
  r.float_formats = (f & graphics::kFeatureFloatFormats) != 0;
  r.layered_textures = (f & graphics::kFeatureTextureKinds) != 0;
  r.point_size = (f3 & graphics::kFeature3PointSize) != 0;
  r.sampler_state = (f & graphics::kFeatureAddressModes) != 0 && (f2 & graphics::kFeature2SamplerState) != 0 && (f2 & graphics::kFeature2SeparateFilters) != 0;
  r.max_anisotropy = r.sampler_state ? 16 : 1;
  r.independent_blend = (f & graphics::kFeatureBlendState) != 0 && (f & graphics::kFeatureIndependentBlend) != 0;
  r.provoking_last = (f3 & graphics::kFeature3ProvokingVertexLast) != 0;
  r.viewports = (f2 & graphics::kFeature2Viewports) != 0;
  r.texel_buffers = (f & graphics::kFeatureCompute) != 0 && (f2 & graphics::kFeature2TexelBuffers) != 0 && (f2 & graphics::kFeature2StorageImagesInDraws) != 0;
  r.texture_levels = r.layered_textures && (f2 & graphics::kFeature2MipmappedLayers) != 0 && caps.mipmaps;
  r.stencil = caps.stencil;
  r.texture_buffer_size = r.texel_buffers ? 65536 : 0;
  // The desktop version: 3.3 with all of geometry shaders, instancing, integer and sRGB formats, multiple render targets, stream output,
  // occlusion queries and the constant storage of section 5; otherwise the highest version those satisfy, down to 2.1.
  if (r.geometry && r.instancing && r.integer_formats && r.srgb_formats && r.multiple_targets && r.stream_output && r.occlusion_queries && r.constant_storage) r.major = 3, r.minor = 3;
  else if (r.geometry && r.integer_formats && r.srgb_formats && r.multiple_targets && r.stream_output && r.occlusion_queries && r.constant_storage) r.major = 3, r.minor = 2;
  else if (r.integer_formats && r.srgb_formats && r.multiple_targets && r.stream_output && r.occlusion_queries && r.constant_storage) r.major = 3, r.minor = 1;
  else if (r.integer_formats && r.srgb_formats && r.multiple_targets && r.stream_output && r.occlusion_queries) r.major = 3, r.minor = 0;
  else r.major = 2, r.minor = 1;
  return r;
}

}  // namespace opengl
