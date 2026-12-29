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

// The 3D device of a virtio-gpu with virgl (docs/Hardware/Virtual/VirtioGpu.md sections 9, 10 and 11; docs/Hardware/DriverArchitecture.md
// 4.3): graphics::IGraphicsDevice over one virgl context (VgpuContexts, capset 0), classic 3D resources with guest backing
// (VgpuResources::create_3d_backed) and the virgl command stream (VgpuVirglStream). The host renders with its own GL; the guest never sees
// the pixels unless it transfers them back.
//
// What it implements is the mandatory part of IGraphicsDevice and the blend state (kFeatureBlendState with blend constants); every other
// DeviceInfo bit is clear, and a request that needs one is refused (a pipeline, module, image or buffer is not made, or submit() fails)
// rather than drawn differently:
//   - buffers: vertex and index buffers, a PIPE_BUFFER resource (format R8_UNORM, width = size) whose guest copy map() returns; unmap()
//     sends the bytes with TRANSFER_TO_HOST_3D (unmap_range() only the range).
//   - images: 2D, one level, one sample, B8G8R8A8Unorm or R8G8B8A8Unorm colour images (render target, sampled, presented) and D32Float
//     depth attachments, each a PIPE_TEXTURE_2D resource with a guest backing of width x height x 4 bytes. A colour or depth attachment gets
//     its SURFACE object, a sampled image its SAMPLER_VIEW. Images are stored top row first (no Y_0_TOP flag): the viewport is not flipped,
//     so window row 0 is texel row 0. read_pixels() is TRANSFER_FROM_HOST_3D into the backing; write_pixels()/write_rect() fill the backing
//     and send TRANSFER_TO_HOST_3D.
//   - shader modules: the TGSI text of ShaderModuleDesc::tgsi for the vertex and fragment stages (CREATE_OBJECT SHADER, split over packets
//     when long; token count bound below).
//   - pipelines: a BLEND, DSA, RASTERIZER and VERTEX_ELEMENTS object each; Float1 .. Float4 attributes from vertex buffer 0, up to 4
//     attributes and varyings, up to 2 textures, triangle lists; cull mode, front face, depth test / write and compare, blending.
//   - command buffers: recorded (graphics::CommandRecorder) and translated at submit(): SET_FRAMEBUFFER_STATE and CLEAR for a pass, the
//     viewport and scissor (the whole target until set), BIND_OBJECT / BIND_SHADER of the pipeline, SET_VERTEX_BUFFERS, SET_INDEX_BUFFER,
//     the push constants as constant buffer 0 of both stages (CONST[0..7]), SET_SAMPLER_VIEWS / BIND_SAMPLER_STATES (sampler states made
//     on first use and kept), DRAW_VBO. submit() flushes with a fence and waits for it (5 s): when it returns true the host has done the
//     work.
//   - present(): the image is transferred back and copied into the unit's display (VgpuDisplay), which sends it to the scanouts.
//
// The Gallium numbering the document does not list (blend factors, compare functions, wrap modes, filters, clear bits, primitive types,
// texture targets, cull faces) is taken from the in-tree graphics::virgl table (Graphics/Graphics3D/Virgl/VirglProtocol.hpp); see the
// status file's open gaps.
//
// Not thread-safe (DriverArchitecture.md 4.3: ScheduledDevice serializes the calls). Only in the x86-64 kernel: the Graphics3D layer is
// built into no other image, and the AArch64 kernel is built without floating point.
#pragma once
#if defined(__x86_64__)
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglStream.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/Optional.hpp"

namespace hardware::virtio_gpu {

// Why the last submit() (or the last refused request) failed: last_submit_failure().
enum class VgpuGraphicsFailure : uint32_t {
  None = 0,
  NotReady,          // initialize() did not succeed, or the device was reset
  Recording,         // the command buffer's recording failed (memory, a bad argument)
  NotOurs,           // an object of another device
  OutsidePass,       // a draw or a pass command outside a render pass
  BadPass,           // a pass whose targets this device cannot draw into
  NoPipeline,        // a draw without a pipeline
  NoVertexBuffer,    // a draw of a pipeline with attributes and no vertex buffer bound
  NoIndexBuffer,
  BadTexture,        // a texture unit the pipeline reads unbound, or not a sampled image of this device
  BadSampler,        // a sampler that needs a feature the device does not offer
  Unsupported,       // a command that needs a feature the device does not offer
  Stream,            // the encoder refused a command (shape, capability)
  Submit,            // SUBMIT_3D was not taken
  Wait,              // the fence did not complete within 5 s
  Transfer,          // a transfer to or from the host failed
};

class VgpuGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  static constexpr uint64_t kWaitUs = 5'000'000;
  static constexpr uint64_t kMaxBufferBytes = 256ull << 20;
  static constexpr uint32_t kMaxDimension = 16384;
  static constexpr uint32_t kPushConstantBytes = 128;
  static constexpr uint32_t kTextureUnits = graphics::kBaseTextureUnits;
  static constexpr uint32_t kSamplerStates = 64;
  static constexpr uint32_t kSubContext = 1;

  enum class Init : uint8_t { Ok, NoVirgl, NoCaps, NoContext, NoMemory, Refused };

  VgpuGraphicsDevice(VgpuDevice& device, VgpuContexts& contexts, VgpuResources& resources, VgpuCapsets& capsets, VgpuDisplay* display,
                     allocators::IAllocator& allocator);
  VgpuGraphicsDevice(const VgpuGraphicsDevice&) = delete;
  VgpuGraphicsDevice& operator=(const VgpuGraphicsDevice&) = delete;
  // Destroys what is left (host objects, resources, the context) while the device runs.
  ~VgpuGraphicsDevice();

  // Reads the virgl caps (capset 2, else 1), creates the context and sub-context 1. Ok: the device works. Idempotent once Ok.
  [[nodiscard]] Init initialize();
  bool ready() const { return ready_; }
  // The device was reset (stop, a lost device): nothing exists on the host any more. Objects stay valid for their destroy calls; the
  // memory the device held is freed. initialize() may be called again.
  void device_reset();

  // --- IGraphicsDevice
  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override;
  graphics::IBuffer* create_buffer(uint64_t size, uint32_t usage) override;
  void destroy_buffer(graphics::IBuffer* buffer) override;
  graphics::IImage* create_image(const graphics::ImageDesc& desc) override;
  void destroy_image(graphics::IImage* image) override;
  graphics::IShaderModule* create_shader_module(const graphics::ShaderModuleDesc& desc) override;
  void destroy_shader_module(graphics::IShaderModule* module) override;
  graphics::IPipeline* create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) override;
  void destroy_pipeline(graphics::IPipeline* pipeline) override;
  graphics::ICommandBuffer* create_command_buffer() override;
  void destroy_command_buffer(graphics::ICommandBuffer* commands) override;
  bool submit(graphics::ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override { return static_cast<uint32_t>(failure_); }
  bool present(graphics::IImage* image) override;

  // --- For the tests and the status texts.
  uint32_t context() const { return ctx_; }
  const VgpuVirglCaps& caps() const { return caps_; }
  VgpuGraphicsFailure failure() const { return failure_; }
  uint32_t sampler_state_count() const { return sampler_state_count_; }
  uint64_t held_backings() const { return held_.count(); }
  // The token count the CREATE_OBJECT SHADER of a text of `bytes` bytes carries: an upper bound of the TGSI tokens (section 11: the host
  // allocates that many; every token comes from at least one character of the text, and the header adds a few).
  static uint32_t token_bound(uint64_t bytes);

  class Buffer;
  class Image;
  class Shader;
  class Pipeline;
  class Commands;

 private:
  struct SamplerKey {
    uint32_t s0 = 0;
    uint32_t lod[3] = {};   // bias, min, max (float bits)
    uint32_t handle = 0;
  };
  struct TextureBinding {
    Image* image = nullptr;
    graphics::SamplerDesc sampler;
  };
  // Encodes one command, flushing the buffer once when it is full.
  template <typename F>
  bool emit(F&& encode);
  // SUBMIT_3D of what is encoded (with a fence); `wait`: until the host finished it.
  bool flush(bool wait);
  uint32_t new_handle();
  void fail(VgpuGraphicsFailure why) { failure_ = why; }
  bool destroy_object(uint32_t object, uint32_t handle);
  // A 3D resource with a guest backing of `bytes`, attached to the context. 0 on failure (nothing left behind).
  uint32_t create_resource(const VgpuResources::Create3d& desc, uint64_t bytes, driver::DmaBuffer& backing);
  void release_resource(uint32_t id, driver::DmaBuffer& backing);
  // The sampler state object of `sampler` (made on first use); 0 if the sampler needs a feature the device lacks or the host refused it.
  uint32_t sampler_state(const graphics::SamplerDesc& sampler);
  bool run(Commands& commands);

  VgpuDevice& device_;
  VgpuContexts& contexts_;
  VgpuResources& resources_;
  VgpuCapsets& capsets_;
  VgpuDisplay* display_;
  allocators::IAllocator& allocator_;
  VgpuVirglCaps caps_;
  Optional<VgpuVirglStream> stream_;
  uint32_t ctx_ = 0;
  bool ready_ = false;
  uint32_t next_handle_ = 1;
  VgpuGraphicsFailure failure_ = VgpuGraphicsFailure::None;
  SamplerKey sampler_states_[kSamplerStates];
  uint32_t sampler_state_count_ = 0;
  Hive<Buffer> buffers_;
  Hive<Image> images_;
  Hive<Shader> shaders_;
  Hive<Pipeline> pipelines_;
  Hive<Commands> commands_;
  Hive<driver::DmaBuffer> held_;   // backings the device may still read (an UNREF that timed out), until device_reset()
  uint32_t lost_backings_ = 0;
};

// The objects the device hands out. Their memory is the device's hives: a pointer stays valid until its destroy call.
class VgpuGraphicsDevice::Buffer final : public graphics::IBuffer {
 public:
  Buffer(VgpuGraphicsDevice& device, uint64_t size) : device_(&device), size_(size) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return backing_.view().first(size_); }
  void unmap() override { unmap_range(0, size_); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused = false) override;
  uint32_t resource() const { return id_; }
  bool upload_failed() const { return upload_failed_; }

 private:
  friend class VgpuGraphicsDevice;
  VgpuGraphicsDevice* device_;
  uint64_t size_;
  uint32_t id_ = 0;
  bool upload_failed_ = false;
  driver::DmaBuffer backing_;
};

class VgpuGraphicsDevice::Image final : public graphics::IImage {
 public:
  Image(VgpuGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(&device), desc_(desc) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override;
  const graphics::ImageDesc& desc() const { return desc_; }
  uint32_t resource() const { return id_; }
  uint32_t surface() const { return surface_; }
  uint32_t view() const { return view_; }
  uint32_t virgl_format() const { return virgl_format_; }
  bool is_depth() const { return desc_.format == graphics::Format::D32Float; }
  // TRANSFER_FROM_HOST_3D of the whole image into the backing (the host has finished everything submitted before).
  bool fetch();
  // The backing's row `y` (width texels of 4 bytes).
  ConstByteView row(uint32_t y) const;

 private:
  friend class VgpuGraphicsDevice;
  bool send(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  VgpuGraphicsDevice* device_;
  graphics::ImageDesc desc_;
  uint32_t id_ = 0, surface_ = 0, view_ = 0, virgl_format_ = 0;
  driver::DmaBuffer backing_;
};

class VgpuGraphicsDevice::Shader final : public graphics::IShaderModule {
 public:
  Shader(graphics::ShaderStage stage, uint32_t handle, bool gl_text) : stage_(stage), handle_(handle), gl_text_(gl_text) {}
  graphics::ShaderStage stage() const override { return stage_; }
  uint32_t handle() const { return handle_; }
  bool gl_text() const { return gl_text_; }

 private:
  friend class VgpuGraphicsDevice;
  graphics::ShaderStage stage_;
  uint32_t handle_;
  bool gl_text_;
};

class VgpuGraphicsDevice::Pipeline final : public graphics::IPipeline {
 public:
  uint32_t blend = 0, dsa = 0, rasterizer = 0, elements = 0;
  uint32_t vertex_shader = 0, fragment_shader = 0;
  uint32_t vertex_stride = 0, attribute_count = 0, texture_count = 0;
  bool blend_constant = false;
  uint32_t blend_color[4] = {};   // float bits
  uint32_t constant_bytes() const override { return kPushConstantBytes; }
};

class VgpuGraphicsDevice::Commands final : public graphics::CommandRecorder {
 public:
  explicit Commands(allocators::IAllocator& allocator) : graphics::CommandRecorder(allocator, kPushConstantBytes) {}
};

}  // namespace hardware::virtio_gpu
#endif
