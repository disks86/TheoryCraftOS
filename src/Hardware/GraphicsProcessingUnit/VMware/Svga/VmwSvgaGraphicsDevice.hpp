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

// The 3D engine of a VMware SVGA device as a graphics::IGraphicsDevice (DriverArchitecture.md 4.3; Svga.md 11.1, 11.2, 11.5, 15), on the
// Direct3D 9 style (pre-DX) protocol:
//
//   - a guest-backed context with guest-backed surfaces and shaders where the device has MOBs (SVGA3, SVGA II with GB objects), else a legacy
//     context with host surfaces, whose contents move by SURFACE_DMA through one staging GMR, and host-backed shaders;
//   - images are A8R8G8B8 surfaces (Format::B8G8R8A8Unorm: 0xAARRGGBB in memory order B, G, R, A), depth images Z_D24S8 (D32Float, with the stencil
//     plane); buffers are SVGA3D_BUFFER surfaces; shaders are SM 2/3 token streams (ShaderModuleDesc::d3d9_tokens);
//   - a CommandRecorder is replayed as SETRENDERTARGET, SETVIEWPORT / SETZRANGE, SETSCISSORRECT, SETRENDERSTATE, SETTEXTURESTATE, SET_SHADER,
//     SET_SHADER_CONST (or SET_GB_SHADERCONSTS_INLINE), CLEAR and DRAW_PRIMITIVES, then a fence is waited for;
//   - present() goes by the display's back end: BLIT_SURFACE_TO_SCREEN with screen objects, and with screen targets a read-back into the display's
//     picture, which the display then presents. (The legacy display unit has no 3D, Svga.md 7.3, so PRESENT is not needed.)
//
// DeviceInfo says what is done: lines and points, the blend state with its constant colour, the address modes and border colours, multiple colour
// targets (up to eight, SVGA3D_RT_COLOR0 .. COLOR7) and colour-target gaps (null targets keep their positions, clear every bound colour target,
// and a depth-only pass has no colour target). Everything else (instancing, multisampling, queries, compute, the DX shader models) is left out,
// and the calls of it are refused. A DX context
// would need a TGSI-to-VGPU10 translator that the unit does not have (open gap; the DX state commands themselves are in VmwSvgaDxState).
//
// Suspend (Svga.md 15): evict() reads every surface back into guest memory and destroys the device's objects and the context; restore() defines
// them again on the resumed device and writes the contents back, so the objects the caller holds stay valid across a hibernation.
//
// Not thread-safe as the interface allows (ScheduledDevice serialises the callers); a mutex keeps evict() and restore() - called by the driver
// instance on its own thread - apart from the callers.
//
// AArch64: the interface header needs floating-point registers that the AArch64 kernel is built without (-mgeneral-regs-only), so there this
// file is empty and the instance offers no graphics_device(), as the Adreno and VivGc units do (integration request R3 in the status file).
#pragma once

#if !defined(__aarch64__)
#define VMW_SVGA_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGmr.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRender.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaces.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vmw_svga {

// The parts of the running device the graphics device works through (null where the device has none).
struct VmwSvgaGraphicsParts {
  IVmwSvgaCommandSink* sink = nullptr;
  VmwSvgaFences* fences = nullptr;
  VmwSvgaContexts* contexts = nullptr;
  VmwSvgaShaders* shaders = nullptr;
  VmwSvgaGbSurfaces* gb_surfaces = nullptr;
  VmwSvgaHostSurfaces* host_surfaces = nullptr;
  VmwSvgaGmrs* gmrs = nullptr;
  VmwSvgaDisplay* display = nullptr;
  VmwSvgaScreenObjects* screen_objects = nullptr;
};

enum class GraphicsStatus : uint8_t {
  Ok,
  Unsupported,    // no 3D context kind the device can render with (no pre-DX context, or a legacy context without GMRs to move data through)
  NoMemory,
  DeviceFailed,   // a command was refused, a transfer or a fence did not finish
  NotStarted,
};
const char* graphics_status_name(GraphicsStatus status);

class VmwSvgaGraphicsDevice;

// One device surface of a buffer or an image; sid kInvalidId while evicted.
struct VmwSvgaGfxSurface {
  uint32_t sid = def::kInvalidId;
  VmwSvgaGbSurface* gb = nullptr;   // guest-backed: the surface and its backing
  uint32_t format = 0;              // SVGA3dSurfaceFormat
  uint32_t flags = 0;               // SVGA3dSurface1Flags
  uint32_t width = 0, height = 0;   // level 0 (a buffer: bytes x 1)
  uint32_t mip_levels = 1;
  uint32_t bpp = 0;                 // bytes per pixel (1 for a buffer)
  bool live() const { return sid != def::kInvalidId; }
  // The bytes of all levels, tightly packed (what evict() keeps).
  uint64_t packed_bytes() const;
};

class VmwSvgaGfxBuffer final : public graphics::IBuffer {
 public:
  VmwSvgaGfxBuffer(VmwSvgaGraphicsDevice& device, allocators::IAllocator& allocator) : device_(device), guest_(allocator) {}
  uint64_t size() const override { return bytes_; }
  ByteView map() override;
  void unmap() override;

 private:
  friend class VmwSvgaGraphicsDevice;
  VmwSvgaGraphicsDevice& device_;
  uint64_t bytes_ = 0;
  uint32_t usage_ = 0;
  VmwSvgaGfxSurface surface_;
  ByteBuffer guest_;   // legacy: the CPU's copy (map() returns it; unmap() moves it to the host)
  Optional<ByteBuffer> saved_;   // guest-backed: the contents while evicted
  bool unmap_failed_ = false;
};

class VmwSvgaGfxImage final : public graphics::IImage {
 public:
  explicit VmwSvgaGfxImage(VmwSvgaGraphicsDevice& device) : device_(device) {}
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override;
  uint32_t mip_levels() const override { return desc_.mip_levels; }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override;
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override;
  bool generate_mipmaps() override;

  const graphics::ImageDesc& desc() const { return desc_; }
  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t sid() const { return surface_.sid; }

 private:
  friend class VmwSvgaGraphicsDevice;
  VmwSvgaGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  VmwSvgaGfxSurface surface_;
  Optional<ByteBuffer> saved_;   // the contents while evicted
};

class VmwSvgaGfxShader final : public graphics::IShaderModule {
 public:
  explicit VmwSvgaGfxShader(allocators::IAllocator& allocator) : tokens_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }
  uint32_t svga_type() const { return stage_ == graphics::ShaderStage::Vertex ? def::kShadertypeVs : def::kShadertypePs; }
  const VmwSvgaShader* shader() const { return shader_; }

 private:
  friend class VmwSvgaGraphicsDevice;
  graphics::ShaderStage stage_ = graphics::ShaderStage::Vertex;
  List<uint32_t> tokens_;            // kept to define the shader again after a resume
  VmwSvgaShader* shader_ = nullptr;  // null while evicted
};

class VmwSvgaGfxPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return graphics::kMaxPushConstantBytes; }

 private:
  friend class VmwSvgaGraphicsDevice;
  const VmwSvgaGfxShader* vertex = nullptr;
  const VmwSvgaGfxShader* fragment = nullptr;
  uint32_t vertex_stride = 0;
  graphics::VertexAttribute attributes[graphics::kBaseVertexAttributes] = {};
  uint32_t attribute_count = 0;
  uint32_t texture_count = 0;
  uint32_t color_target_count = 1;
  // The render states the pipeline sets when it is bound (SETRENDERSTATE).
  RenderState states[24];
  uint32_t state_count = 0;
  bool stencil = false;
};

// The recorder a command buffer is (final, so the hive may destroy it by its own type).
class VmwSvgaGfxCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class VmwSvgaGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  static constexpr uint32_t kStagingBytes = 64 * 1024;   // the legacy path's staging GMR
  static constexpr uint32_t kFlipRegister = 31;           // c31 = (1, -1, 1, 1) of every vertex shader (ShaderModuleDesc::d3d9_tokens)
  static constexpr uint32_t kMaxDimension = 4096;

  explicit VmwSvgaGraphicsDevice(allocators::IAllocator& allocator);
  ~VmwSvgaGraphicsDevice();
  VmwSvgaGraphicsDevice(const VmwSvgaGraphicsDevice&) = delete;
  VmwSvgaGraphicsDevice& operator=(const VmwSvgaGraphicsDevice&) = delete;

  // Picks the context kind, creates the context and (legacy) the staging GMR, sets c31.
  [[nodiscard]] GraphicsStatus start(const VmwSvgaGraphicsParts& parts);
  // Svga.md 15 step 1: every surface's contents into guest memory, then the device's surfaces, shaders and the context destroyed. On failure what
  // was evicted is defined again (the device runs on as before).
  [[nodiscard]] GraphicsStatus evict();
  // After a resume: the context, the shaders and the surfaces defined again on `parts` and their contents written back.
  [[nodiscard]] GraphicsStatus restore(const VmwSvgaGraphicsParts& parts);
  // The device is going down: its objects destroyed (while commands can still be sent). Every call fails afterwards; the caller's objects can still
  // be destroyed.
  void shutdown();

  bool started() const { return started_; }
  bool evicted() const { return evicted_; }
  bool lost() const { return lost_; }
  bool guest_backed() const { return guest_backed_; }
  uint32_t cid() const { return context_ != nullptr ? context_->cid : def::kInvalidId; }
  uint32_t objects() const;   // buffers, images, shader modules (what evict() has to carry)
  uint32_t handles() const;   // every object a caller holds (pipelines and command buffers too)

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kMaxDimension; }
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
  uint32_t last_submit_failure() const override { return failure_line_; }
  bool present(graphics::IImage* image) override;

  // --- For the resource classes (each takes the mutex).
  [[nodiscard]] bool buffer_unmap(VmwSvgaGfxBuffer& buffer);
  [[nodiscard]] bool image_write(VmwSvgaGfxImage& image, uint32_t level, const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch);
  [[nodiscard]] bool image_read(VmwSvgaGfxImage& image, uint32_t level, ArrayView<uint32_t> out);
  bool usable() const { return started_ && !evicted_ && !lost_; }
  allocators::IAllocator& allocator() const { return allocator_; }

 private:
  // Surfaces.
  [[nodiscard]] bool define_surface(VmwSvgaGfxSurface& surface);
  void destroy_surface(VmwSvgaGfxSurface& surface);
  // A box of level `mip` (rows of `w` units of surface.bpp bytes, `pitch` bytes apart in `data`) to the device, or back.
  [[nodiscard]] bool write_box(VmwSvgaGfxSurface& surface, uint32_t mip, uint32_t x, uint32_t y, uint32_t w, uint32_t h, ConstByteView data, uint64_t pitch);
  [[nodiscard]] bool read_box(VmwSvgaGfxSurface& surface, uint32_t mip, uint32_t x, uint32_t y, uint32_t w, uint32_t h, ByteView data, uint64_t pitch);
  [[nodiscard]] bool dma_band(VmwSvgaGfxSurface& surface, uint32_t mip, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool write);
  // All levels packed (evict / restore).
  [[nodiscard]] bool save_surface(VmwSvgaGfxSurface& surface, Optional<ByteBuffer>& out);
  [[nodiscard]] bool load_surface(VmwSvgaGfxSurface& surface, ConstByteView packed);
  // Shaders.
  [[nodiscard]] bool define_shader(VmwSvgaGfxShader& shader);
  // The context, its c31, and the staging GMR.
  [[nodiscard]] GraphicsStatus open_context();
  void close_context();
  // The command stream of a submit.
  template <class F>
  [[nodiscard]] bool emit(F&& write);
  [[nodiscard]] bool flush();
  [[nodiscard]] bool wait_idle();
  bool fail_at(uint32_t line) {
    failure_line_ = line;
    return false;
  }
  [[nodiscard]] bool run(const graphics::CommandRecorder& recorder);
  [[nodiscard]] bool present_screen_objects(VmwSvgaGfxImage& image);
  [[nodiscard]] bool present_screen_targets(VmwSvgaGfxImage& image);
  [[nodiscard]] bool build_pipeline(VmwSvgaGfxPipeline& pipeline, const graphics::GraphicsPipelineDesc& desc);
  bool owns(const VmwSvgaGfxImage* image) const { return image != nullptr && images_.contains(image); }
  bool owns(const VmwSvgaGfxBuffer* buffer) const { return buffer != nullptr && buffers_.contains(buffer); }

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  VmwSvgaGraphicsParts parts_;
  VmwSvgaContext* context_ = nullptr;
  Hive<VmwSvgaGfxBuffer> buffers_;
  Hive<VmwSvgaGfxImage> images_;
  Hive<VmwSvgaGfxShader> shaders_;
  Hive<VmwSvgaGfxPipeline> pipelines_;
  Hive<VmwSvgaGfxCommands> recorders_;
  driver::DmaBuffer staging_;
  uint32_t staging_gmr_ = def::kInvalidId;
  ByteBuffer stream_;
  uint8_t scratch_[4096];   // one command being written
  uint32_t failure_line_ = 0;
  bool started_ = false;
  bool evicted_ = false;
  bool lost_ = false;
  bool guest_backed_ = false;
};

}  // namespace hardware::vmw_svga

#endif  // !__aarch64__
