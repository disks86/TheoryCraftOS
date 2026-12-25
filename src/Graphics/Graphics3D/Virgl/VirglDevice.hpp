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

#pragma once
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu.hpp"

namespace graphics {

// IGraphicsDevice on a virtio-gpu with virgl: QEMU runs the work on the host's
// OpenGL. Resources are host-side virgl resources (buffers keep a guest copy that
// is pushed to the host on unmap()); a submit translates the recorded commands to
// the virgl command stream (Gallium-style state objects, TGSI shaders). Images are
// only read back to the CPU on request (IImage::read_pixels).
class VirglDevice final : public IGraphicsDevice {
 public:
  explicit VirglDevice(hardware::VirtioGpu& gpu) : gpu_(gpu) {}
  ~VirglDevice();

  // The formats numbered from 64: what the host's sampler and render masks say of each one's host format (virgl_caps_v1), and what the image units take (no 96-bit, shared-exponent,
  // 5:6:5 / 5:5:5:1 / 4:4:4:4 or alpha-only images in GLSL); levels for the packed 32-bit ones, and for every one with kFeature2MipmappedLayers; the block-compressed ones as blocks.
  uint32_t format_caps(Format f) const override;
  uint32_t max_image_dimension() const override;
  DeviceInfo info() const override {
    // (compute only when the host says it has it: a compute shader on a host without loses the whole context)
    return {"virgl (virtio-gpu)", DeviceKind::VirtualGpu, true, kMaxPushConstantBytes, kFeatureBlendState | kFeatureVertexFormats | kFeatureAddressModes | kFeatureClipDistances | kFeatureTexelAccess | kFeatureSystemInputs | kFeatureInstancing | kFeatureLines | kFeatureMultipleTargets | kFeatureFloatFormats | kFeatureOcclusionQueries | kFeatureStatisticsQueries | kFeatureTimestampQueries | kFeatureDepthResolve | kFeatureStreamOutput | kFeatureTextureKinds | kFeatureCompressedFormats | kFeatureIndependentBlend | (gpu_.virgl_has_compute() ? kFeatureCompute | kFeatureStorageInDraws | kFeatureFragmentStores | kFeatureVertexStores | kFeatureGeometryStores | (gpu_.virgl_has_tessellation() ? kFeatureTessellationStores : 0u) : 0u) | (gpu_.virgl_has_geometry() ? kFeatureGeometryShaders : 0u) | (gpu_.virgl_has_tessellation() ? kFeatureTessellation : 0u) | kFeatureSrgbFormats | kFeatureUnorm16Formats | kFeatureIntegerFormats | kFeatureSnormFormats | (gpu_.virgl_max_samples() >= 2 ? kFeatureMultisample : 0u),
            (gpu_.virgl_max_samples() >= 2 ? 1u << 2 : 0u) | (gpu_.virgl_max_samples() >= 4 ? 1u << 4 : 0u), limits(), true,
            // (storage images with the host's compute shaders (GLSL 4.30: image load / store); layers from geometry shaders' gl_Layer; the R32 formats GL 3 has)
            (gpu_.virgl_has_compute() ? kFeature2StorageImages | kFeature2StorageImagesInDraws | kFeature2TexelBuffers | kFeature2StorageImagesAllStages : 0u) | (gpu_.virgl_has_geometry() ? kFeature2LayeredTargets : 0u) | kFeature2SingleChannelFormats | kFeature2DepthTextures |
            (gpu_.virgl_has_compute() ? kFeature2MipmappedLayers : 0u) |   // (levels of every image and views of them need the host's texture views: GL 4.3, as compute)
            // (the least and greatest samples of a colour image: a pass of texel fetches, extreme_resolve)
            kFeature2ColorResolveModes |
            // (the planes of depth images by transfers, whole subresources of depth and multisampled images by blits)
            kFeature2DepthCopies |
            // (polygon modes, polygon offset, depth clamp, two-sided stencil, logic operations and border colours are GL 3.3 core, anisotropic filtering GL 4.6 / an extension every
            // desktop GL host has; dual-source blending when the host blends one target so)
            kFeature2RasterizerState | kFeature2LogicOps | kFeature2SamplerState | kFeature2SeparateFilters | kFeature2LineModes | (gpu_.virgl_max_dual_source_targets() >= 1 ? kFeature2DualSourceBlend : 0u) |
            // (sixteen viewports, which geometry shaders pick with gl_ViewportIndex; a vertex or evaluation shader's layer and viewport the host does not take from virgl's shaders)
            (gpu_.virgl_has_geometry() && gpu_.virgl_max_viewports() >= kMaxViewports ? kFeature2Viewports : 0u),
            // (multisampled images read by shaders - texelFetch of sampler2DMS / sampler2DMSArray, depth ones too, GL 3.2 -, arrays of them drawn into a layer at a time; and the
            // per-sample shading, interpolateAt* and gl_SampleMask(In) of GL 4.0, which the TGSI's SAMPLEID, SAMPLEMASK, INTERP_* and CENTROID / SAMPLE inputs become. No inner
            // coverage: virgl has no conservative rasterization)
            (gpu_.virgl_max_samples() >= 2 ? kFeature3MultisampleLoads | kFeature3MultisampleDepthLoads | kFeature3InterpolationModes | kFeature3SampleShading | kFeature3EvaluateAttributes |
                                                 kFeature3Coverage | (gpu_.virgl_has_geometry() ? kFeature3MultisampleArrays : 0u)
                                           : kFeature3InterpolationModes) |
            // (a slot with no buffer reads a buffer of zeros of the device's at stride 0, and strides of 0 are the host's glBindVertexBuffer(s) ones: GL 4.3's vertex attribute
            // bindings, which virglrenderer uses where the host has them - as it has compute -; its older glVertexAttribPointer path takes 0 as "tightly packed")
            (gpu_.virgl_has_compute() ? kFeature3NullVertexBuffers | kFeature3ZeroStride : 0u) |
            // (OpenGL's own rasterizer state, GL 3.2 core: the last vertex provoking - flatshade_first off -, sized square points with gl_PointSize / glPointSize, gl_PointCoord and
            // GL_POINT_SPRITE_COORD_ORIGIN, and glPolygonMode's GL_POINT. Not the front and back faces filled apart: the host's core profile has GL_FRONT_AND_BACK only, and
            // virglrenderer fills both as the front - kFeature3SeparateFillModes is not offered)
            kFeature3ProvokingVertexLast | kFeature3PointSize | kFeature3PolygonModes |
            // (bound constant buffers: the host's uniform buffers 1 .. 14 of each stage - GL 3.1's uniform blocks, 64 KiB each on the desktop GL hosts -, bound with SET_UNIFORM_BUFFER)
            (gpu_.virgl_max_uniform_blocks() >= kMaxBoundConstantBuffers + 1 ? kFeature3BoundConstantBuffers : 0u),
            // (cull distances: gl_CullDistance, GL 4.5 core - the TGSI's NUM_CULLDIST_ENABLED, which virglrenderer writes as gl_CullDistance on such a host;
            // colour target gaps: a null colour surface in SET_FRAMEBUFFER_STATE)
            kFeature4ColorTargetGaps | (gpu_.virgl_has_cull_distance() ? kFeature4CullDistances : 0u)};
  }
  // What the host's GL has (GL 3.3, which the TGSI it is given needs, at least): 16 texture units in each stage (GL_MAX_TEXTURE_IMAGE_UNITS, GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS), 16
  // vertex attributes (GL_MAX_VERTEX_ATTRIBS); varyings: the vertex shader's outputs are 16 vectors in GL 4 (GL_MAX_VERTEX_OUTPUT_COMPONENTS 64), 15 in GL 3.3 (GL_MAX_VARYING_COMPONENTS
  // 60), and the translated shaders spend one on a copy of the position (for stream output: D3d9Tgsi.cpp extra()).
  DeviceLimits limits() const {
    DeviceLimits l;
    l.texture_units = kMaxTextureUnits;
    l.vertex_attributes = kMaxVertexAttributes;
    l.varyings = gpu_.virgl_has_tessellation() ? 15 : 14;   // (GLSL 4.00 and later: a GL 4 host)
    // (a GL 4 host's control stage puts out 32 vectors per control point, GL_MAX_TESS_CONTROL_OUTPUT_COMPONENTS 128: one is the position, one kept spare)
    l.control_varyings = gpu_.virgl_has_tessellation() ? 30 : 0;
    l.color_targets = kMaxColorTargets;     // (GL_MAX_DRAW_BUFFERS is at least 8)
    l.vertex_buffers = kMaxVertexBuffers;   // (a per-vertex and a per-instance binding for each: GL_MAX_VERTEX_ATTRIB_BINDINGS is at least 16)
    l.depth_bias = true;
    l.sampled_depth = true;
    // (constants for the GL path's large programs: 960 vec4s, under what every GL 4 host's uniform limit takes - radeonsi 4096, NVIDIA 1024 - with room for the
    // host's own uniforms; a shader past the host's limit would lose the whole context)
    l.shader_constant_bytes = 960 * 16;
    l.stencil = true;                       // (Z32_FLOAT_S8X24_UINT depth images; the DSA object's stencil state)                 // (a depth image that is a sampler view too: VirglImage)                    // (the rasterizer's offset_tri / line / point, units and scale: glPolygonOffset on the host)
    return l;
  }

  IBuffer* create_buffer(uint64_t size, uint32_t usage) override;
  void destroy_buffer(IBuffer* buffer) override;
  IImage* create_image(const ImageDesc& desc) override;
  void destroy_image(IImage* image) override;
  IShaderModule* create_shader_module(const ShaderModuleDesc& desc) override;
  void destroy_shader_module(IShaderModule* module) override;
  IPipeline* create_graphics_pipeline(const GraphicsPipelineDesc& desc) override;
  IPipeline* create_compute_pipeline(const IShaderModule* shader) override;
  void destroy_pipeline(IPipeline* pipeline) override;
  ICommandBuffer* create_command_buffer() override;
  void destroy_command_buffer(ICommandBuffer* commands) override;

  void interrupt_clock() override { clock_interrupted_ = true; }
  bool submit(ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override { return __atomic_load_n(&submit_failure_line_, __ATOMIC_RELAXED); }
  bool present(IImage* image) override;

  // The queries of one submit and their counts (VirglDevice.cpp): waited for in submit(), or by the command buffer when a count is asked for (ICommandBuffer::defer_query_results).
  struct SubmitQueries;

  // Used by the resource classes (not part of IGraphicsDevice).
  hardware::VirtioGpu& gpu() { return gpu_; }
  // SUBMIT_3D. Without a fence (the default) the host takes the commands and the GPU runs them while we go on; `fence`: the answer waits for the GPU (and has the host poll).
  // `answered`: wait for the host to have taken it in even without a fence (else such a stream goes without waiting: VirtioGpu::submit_virgl_unanswered).
  bool send_commands(const uint32_t* dwords, uint32_t count, bool fence = false, bool answered = false);
  uint32_t new_handle() { return next_handle_++; }      // (one thread at a time: every user reaches the device through RenderNode's LockedDevice)
  // Whether the host's GPU may still be running work numbered `work` (VirtioGpu::work_sent; 0 is no work), or work of a submit that used more buffers than it
  // kept track of (all buffers count as used by it).
  bool in_flight(uint64_t work) const {
    const uint64_t all = __atomic_load_n(&all_used_until_, __ATOMIC_ACQUIRE);
    const uint64_t last = work > all ? work : all;
    return last != 0 && last > gpu_.work_done();
  }
  // Waits until the host's GPU has finished all the work given to it so far (a fenced empty submission).
  bool wait_for_gpu();
  bool destroy_object(uint32_t handle);
  // The host-side sampler state object for `sampler`, made on first use (0 if the host refuses it).
  uint32_t sampler_state(const SamplerDesc& sampler);
  // A vertex buffer of zeros (kFeature3NullVertexBuffers: what a slot with no buffer reads, at stride 0), made on first use; nullptr if the host will not make one.
  IBuffer* zero_vertex_buffer();
  IBuffer* zero_constant_buffer();

 private:
  bool clock_interrupted_ = false;   // (until a disjoint query has said so)
  // Whether the host's blend factors may still name the second source (a dual-source pipeline was bound): the next other pipeline is bound by its blend object's reset variant
  // (VirglPipeline::blend_reset), because the host's OpenGL refuses draws into several targets while they do.
  bool host_dual_source_factors_ = false;
  kernel::Mutex submit_lock_{true};   // (held through a submit: see submit(); fair, as LockedDevice's)
  // Host queries the host has finished with, kept for the next queries of their type: their query object and its result buffer (16 bytes). Making one is three fenced commands
  // for the buffer and letting it go two more and a command for the object, for every query of every submit. Touched only with submit_lock_ held; past kSpareQueries they go.
  static constexpr uint32_t kSpareQueries = 512;
  struct SpareQuery {
    IBuffer* buffer = nullptr;   // (a VirglBuffer)
    uint32_t object = 0;
    uint32_t type = 0;
  };
  SpareQuery spare_queries_[kSpareQueries] = {};
  uint32_t spare_query_count_ = 0;
  uint32_t submit_failure_line_ = 0;
  bool query_timeout_said_ = false;   // (the log has said once that a host query timed out)
  // The host left a pipeline statistics query unfinished: from then on such queries count 0 without being waited for, which would hold every submit that has one for
  // the whole wait. (What was seen with Unigine Heaven was a lost host context - after a host GL error nothing the context is given runs, its queries included -; with
  // that cause gone the host finishes them. This stays as the guard for a host that does not.)
  bool host_statistics_stall_ = false;
  uint32_t images_refused_said_ = 0;
  IImage* image_refused(const ImageDesc& desc, uint32_t line);
  bool submit_failed(uint32_t line);   // (the line of VirglDevice.cpp where a submit gave up: last_submit_failure; the first few are logged)
  uint32_t submit_failures_said_ = 0;
  uint32_t submit_failure_lines_[16] = {};   // (the lines said once)
  hardware::VirtioGpu& gpu_;
  uint32_t next_handle_ = 1;  // object handles share one namespace per context
  uint64_t all_used_until_ = 0;   // the last work of a submit that used too many buffers to note each one (see in_flight)
  // The host's sampler state objects, by what they are: filter (bit 0), the two address modes (3 bits each), the border colour (2 bits), the mip filter (2 bits), the anisotropy
  // (bits 16 ..), the level-of-detail bias and limits (as they are given, within the host's range) and the border colour's channels.
  struct SamplerState {
    uint32_t bits = 0;
    float bias = 0, min_lod = 0, max_lod = 0;
    uint32_t border[4] = {};   // (the colour's bits)
    uint32_t handle = 0;
  };
  static constexpr uint32_t kSamplerStates = 256;
  SamplerState sampler_states_[kSamplerStates];
  uint32_t sampler_state_count_ = 0;
  IBuffer* zero_vertex_buffer_ = nullptr;
  IBuffer* zero_constant_buffer_ = nullptr;
};

}  // namespace graphics
