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

// ICommandBuffer implementation that just records: backends execute the list
// at submit time (the software device by rasterizing, the GPU device by
// translating to its command stream).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "ObjectContainer/List.hpp"

namespace graphics {

struct RecordedCommand {
  enum class Type : uint8_t {
    BeginRenderPass, BindPipeline, BindVertexBuffer, BindIndexBuffer, PushConstants, BindTexture, SetViewport, SetScissor,
    Draw, DrawIndexed, EndRenderPass, SetTopology, BeginQuery, EndQuery, BindComputePipeline, BindStorageBuffer, Dispatch, Resolve, SetPatchPoints, BindStreamOutput, BindStorageImage, BindStorageTexelBuffer,
    SetViewportAt, SetScissorAt,   // (viewport or scissor `unit` of `count`: set_viewports / set_scissors, one command for each)
    // (set_depth_bounds: `count` the enable, viewport.min_depth / max_depth the bounds; set_sample_positions: `count` samples, `first` pixels, the positions as x, y bytes in the
    // constants at constants_offset; set_view_instance: `count` the view, `first` the viewport offset, `unit` the layer offset; set_shading_rate: `count` the rate, `first` the
    // combiners (primitive | image << 8); set_shading_rate_image: `image`)
    SetDepthBounds, SetSamplePositions, SetViewInstance, SetShadingRate, SetShadingRateImage,
    CopySamples,   // (copy_samples: `image` the destination, `image2` the source, `scissor` the region, `count` and `first` x and y)
    // (copy_image: as CopySamples, with `unit` the destination's level | the source's << 16 and `offset` the destination's layer | the source's << 32)
    CopyImage,
  };
  Type type = Type::Draw;
  RenderPassBegin pass;
  const IPipeline* pipeline = nullptr;
  IBuffer* buffer = nullptr;
  uint64_t offset = 0;
  uint64_t end = kStreamOutputNoEnd;   // (BindStreamOutput: where the writes stop)
  IndexType index_type = IndexType::Uint16;
  uint32_t constants_offset = 0, constants_size = 0;  // into CommandRecorder::constants()
  Viewport viewport;
  Rect2D scissor;
  uint32_t count = 0, first = 0;
  int32_t vertex_offset = 0;
  uint32_t instance_count = 1, first_instance = 0;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;   // SetTopology
  uint32_t unit = 0;       // BindTexture; the slot of BeginQuery; the slot of BindVertexBuffer
  IImage* image = nullptr;
  IImage* image2 = nullptr;   // Resolve: the source (image is the destination; `first` the source's layer)
  SamplerDesc sampler;
  StorageImageView storage_view;   // BindStorageImage (the slot in `unit`, the image in `image`)
  TexelBufferView texel_view;      // BindStorageTexelBuffer (the slot in `unit`, the buffer in `buffer`)
  // BindTexture through a view (bind_texture_view): `has_view` and the view (a plain bind_texture sees the whole image as its own kind)
  bool has_view = false;
  TextureView texture_view;
};

class CommandRecorder : public ICommandBuffer {
 public:
  // (max_constant_bytes: what push_constants takes - a device's DeviceLimits::shader_constant_bytes, or kMaxPushConstantBytes)
  explicit CommandRecorder(allocators::IAllocator& allocator, uint32_t max_constant_bytes = kMaxPushConstantBytes)
      : commands_(allocator), constants_(allocator), max_constant_bytes_(max_constant_bytes > kMaxShaderConstantBytes ? kMaxShaderConstantBytes : max_constant_bytes) {}

  void begin() override {
    commands_.clear();
    constants_.clear();
    pushed_offset_ = pushed_size_ = 0;
    for (bool& done : result_done_) done = false;
    ok_ = true;
  }
  void begin_render_pass(const RenderPassBegin& pass) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BeginRenderPass;
    c.pass = pass;
  }
  void bind_pipeline(const IPipeline* pipeline) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindPipeline;
    c.pipeline = pipeline;
  }
  void bind_vertex_buffer(IBuffer* buffer, uint64_t offset) override { bind_vertex_buffer_slot(0, buffer, offset); }
  // (a replaying device reads the slot from `unit`; one with a single vertex buffer never gets another than 0)
  void bind_vertex_buffer_slot(uint32_t slot, IBuffer* buffer, uint64_t offset) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindVertexBuffer;
    c.buffer = buffer;
    c.offset = offset;
    c.unit = slot;
  }
  void bind_index_buffer(IBuffer* buffer, IndexType type, uint64_t offset) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindIndexBuffer;
    c.buffer = buffer;
    c.index_type = type;
    c.offset = offset;
  }
  void push_constants(const void* data, uint32_t size) override {
    if (!data || size > max_constant_bytes_ || size % 16 != 0) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::PushConstants;
    c.constants_offset = static_cast<uint32_t>(constants_.count());
    c.constants_size = size;
    if (!constants_.append(ConstByteView(static_cast<const uint8_t*>(data), size))) {
      ok_ = false;
      pushed_offset_ = pushed_size_ = 0;
      return;
    }
    pushed_offset_ = c.constants_offset;
    pushed_size_ = size;
  }
  ConstByteView pushed_constants() const override {
    ConstByteView last;
    return pushed_size_ && constants().try_subview(pushed_offset_, pushed_size_, &last) ? last : ConstByteView();
  }
  void bind_texture(uint32_t unit, IImage* image, const SamplerDesc& sampler) override {
    if (unit >= kMaxTextureUnits || !image) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindTexture;
    c.unit = unit;
    c.image = image;
    c.sampler = sampler;
  }
  void bind_texture_view(uint32_t unit, IImage* image, const SamplerDesc& sampler, const TextureView& view) override {
    if (unit >= kMaxTextureUnits || !image) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindTexture;
    c.unit = unit;
    c.image = image;
    c.sampler = sampler;
    c.has_view = true;
    c.texture_view = view;
  }
  void set_viewport(const Viewport& viewport) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetViewport;
    c.viewport = viewport;
  }
  void set_scissor(const Rect2D& scissor) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetScissor;
    c.scissor = scissor;
  }
  void set_viewports(ArrayView<const Viewport> viewports) override {
    for (uint32_t i = 0; i < viewports.size() && i < kMaxViewports; ++i) {
      RecordedCommand& c = fresh();
      c.type = RecordedCommand::Type::SetViewportAt;
      c.viewport = viewports[i];
      c.unit = i;
      c.count = static_cast<uint32_t>(viewports.size() < kMaxViewports ? viewports.size() : kMaxViewports);
    }
  }
  void set_scissors(ArrayView<const Rect2D> scissors) override {
    for (uint32_t i = 0; i < scissors.size() && i < kMaxViewports; ++i) {
      RecordedCommand& c = fresh();
      c.type = RecordedCommand::Type::SetScissorAt;
      c.scissor = scissors[i];
      c.unit = i;
      c.count = static_cast<uint32_t>(scissors.size() < kMaxViewports ? scissors.size() : kMaxViewports);
    }
  }
  void draw(uint32_t vertex_count, uint32_t first_vertex, uint32_t instance_count, uint32_t first_instance) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::Draw;
    c.count = vertex_count;
    c.first = first_vertex;
    c.instance_count = instance_count;
    c.first_instance = first_instance;
  }
  void draw_indexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset, uint32_t instance_count, uint32_t first_instance) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::DrawIndexed;
    c.count = index_count;
    c.first = first_index;
    c.vertex_offset = vertex_offset;
    c.instance_count = instance_count;
    c.first_instance = first_instance;
  }
  void set_depth_bounds(bool enable, float min, float max) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetDepthBounds;
    c.count = enable ? 1 : 0;
    c.viewport.min_depth = min;
    c.viewport.max_depth = max;
  }
  void set_sample_positions(uint32_t samples, uint32_t pixels, ArrayView<const SamplePosition> positions) override {
    if (pixels != 0 && (uint64_t{samples} * pixels > kMaxSamplePositions || positions.size() < uint64_t{samples} * pixels)) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetSamplePositions;
    c.count = samples;
    c.first = pixels;
    c.constants_offset = static_cast<uint32_t>(constants_.count());
    c.constants_size = pixels ? samples * pixels * 2 : 0;
    for (uint32_t i = 0; pixels && i < samples * pixels; ++i)
      if (!constants_.push_back(static_cast<uint8_t>(positions[i].x)) || !constants_.push_back(static_cast<uint8_t>(positions[i].y))) ok_ = false;
  }
  void set_view_instance(uint32_t view_id, uint32_t viewport_offset, uint32_t layer_offset) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetViewInstance;
    c.count = view_id;
    c.first = viewport_offset;
    c.unit = layer_offset;
  }
  void set_shading_rate(uint32_t rate, ShadingRateCombiner primitive, ShadingRateCombiner image) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetShadingRate;
    c.count = rate;
    c.first = static_cast<uint32_t>(primitive) | static_cast<uint32_t>(image) << 8;
  }
  void set_shading_rate_image(IImage* image) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetShadingRateImage;
    c.image = image;
  }
  void set_patch_control_points(uint32_t count) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetPatchPoints;
    c.count = count;
  }
  void set_primitive_topology(PrimitiveTopology topology) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::SetTopology;
    c.topology = topology;
  }
  void end_render_pass() override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::EndRenderPass;
  }
  void resolve_image(IImage* destination, IImage* source, ResolveMode mode) override { resolve_layer(destination, source, 0, mode); }
  void resolve_layer(IImage* destination, IImage* source, uint32_t source_layer, ResolveMode mode) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::Resolve;
    c.count = static_cast<uint32_t>(mode);
    c.first = source_layer;   // (the source's layer)
    c.image = destination;
    c.image2 = source;
  }
  void copy_samples(IImage* destination, IImage* source, const Rect2D& region, uint32_t x, uint32_t y) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::CopySamples;
    c.image = destination;
    c.image2 = source;
    c.scissor = region;
    c.count = x, c.first = y;
  }
  void copy_image(IImage* destination, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, IImage* source, uint32_t source_level, uint32_t source_layer, const Rect2D& region) override {
    if (!destination || !source || level > 0xFFFF || source_level > 0xFFFF) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::CopyImage;
    c.image = destination;
    c.image2 = source;
    c.scissor = region;
    c.count = x, c.first = y;
    c.unit = level | (source_level << 16);
    c.offset = uint64_t{layer} | (uint64_t{source_layer} << 32);
  }
  void bind_stream_output(uint32_t slot, IBuffer* buffer, uint64_t offset, uint64_t end = kStreamOutputNoEnd) override {
    if (slot >= kMaxStreamOutputBuffers) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindStreamOutput;
    c.unit = slot;
    c.buffer = buffer;
    c.offset = offset;
    c.end = end;
  }
  void bind_compute_pipeline(const IPipeline* pipeline) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindComputePipeline;
    c.pipeline = pipeline;
  }
  void bind_storage_buffer(uint32_t slot, IBuffer* buffer, uint64_t offset, uint64_t size) override {
    if (slot >= kMaxStorageBuffers) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindStorageBuffer;
    c.unit = slot;
    c.buffer = buffer;
    c.offset = offset;
    c.count = static_cast<uint32_t>(size > 0xFFFFFFFFu ? 0xFFFFFFFFu : size);
  }
  void bind_storage_image(uint32_t slot, IImage* image, const StorageImageView& view) override {
    if (slot >= kMaxStorageImages) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindStorageImage;
    c.unit = slot;
    c.image = image;
    c.storage_view = view;
  }
  void bind_storage_texel_buffer(uint32_t slot, IBuffer* buffer, const TexelBufferView& view) override {
    if (slot >= kMaxImageSlots) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BindStorageTexelBuffer;
    c.unit = slot;
    c.buffer = buffer;
    c.texel_view = view;
  }
  void dispatch(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::Dispatch;
    c.count = groups_x, c.first = groups_y, c.instance_count = groups_z;
  }
  void begin_occlusion_query(uint32_t slot) override { begin_query(slot, QueryKind::Occlusion); }
  void begin_query(uint32_t slot, QueryKind kind, uint32_t stream = 0) override {
    if (slot >= kMaxOcclusionQueries) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::BeginQuery;
    c.unit = slot;
    c.count = static_cast<uint32_t>(kind) | (stream & 3) << 8;
  }
  // (EndQuery: `count` 1 and the slot in `unit`, or `count` 0 for the most recent query still open)
  void end_occlusion_query() override {
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::EndQuery;
  }
  void end_query(uint32_t slot) override {
    if (slot >= kMaxOcclusionQueries) {
      ok_ = false;
      return;
    }
    RecordedCommand& c = fresh();
    c.type = RecordedCommand::Type::EndQuery;
    c.unit = slot;
    c.count = 1;
  }
  bool occlusion_result(uint32_t slot, uint64_t* samples) const override { return query_value(slot, 0, samples); }
  bool query_value(uint32_t slot, uint32_t index, uint64_t* value) const override {
    if (slot >= kMaxOcclusionQueries || index >= kMaxQueryValues || !result_done_[slot]) return false;
    *value = results_[slot][index];
    return true;
  }
  // For the device that ran the commands: what the query of `slot` counted (value 0; the others 0 too).
  void set_occlusion_result(uint32_t slot, uint64_t samples) {
    if (slot >= kMaxOcclusionQueries) return;
    for (uint64_t& v : results_[slot]) v = 0;
    results_[slot][0] = samples;
    result_done_[slot] = true;
  }
  // ... or all its values (at most kMaxQueryValues; the rest 0).
  void set_query_values(uint32_t slot, ArrayView<const uint64_t> values) {
    if (slot >= kMaxOcclusionQueries) return;
    for (uint32_t i = 0; i < kMaxQueryValues; ++i) results_[slot][i] = i < values.size() ? values[i] : 0;
    result_done_[slot] = true;
  }
  bool end() override { return ok_; }

  const List<RecordedCommand>& commands() const { return commands_; }
  ConstByteView constants() const { return ConstByteView(constants_.view()); }

 private:
  // The next command, built in its place in the list (a record is some hundreds of bytes: it is not built aside and copied). Without memory the recording has failed, and
  // the command is written into a record that nothing reads.
  RecordedCommand& fresh() {
    RecordedCommand* c = commands_.emplace_back();
    if (c) return *c;
    ok_ = false;
    return unrecorded_;
  }

  List<RecordedCommand> commands_;
  RecordedCommand unrecorded_;
  List<uint8_t> constants_;
  uint32_t pushed_offset_ = 0, pushed_size_ = 0;   // the last push_constants' bytes in constants_ (pushed_size_ 0: none since begin())
  uint32_t max_constant_bytes_ = kMaxPushConstantBytes;
  uint64_t results_[kMaxOcclusionQueries][kMaxQueryValues] = {};
  bool result_done_[kMaxOcclusionQueries] = {};
  bool ok_ = true;
};

}  // namespace graphics
