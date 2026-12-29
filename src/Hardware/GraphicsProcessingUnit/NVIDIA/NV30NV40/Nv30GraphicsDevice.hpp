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

// The 3D device of an NV30/NV40 board (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the command layer of
// docs/Hardware/Nvidia/NV30NV40.md section 11 (Nv30Render, Nv30Surface), the shader compiler (Nv30ShaderBackend) and the buffer manager
// (Nv30BufferManager).
//
//   - Objects: the chip's 3D object on subchannel 7 of the kernel channel with the DMA objects Mesa creates for it (a null object, a fence
//     notifier at the start of a pinned GART page, a general notifier, a query notifier of 4096 - 128 bytes), then the start-up sequence.
//     The 2D objects of the Mesa set are not bound: nothing here blits (uploads are CPU writes through BAR1 or the GART pages, present is
//     an M2MF copy on the kernel channel's own M2MF subchannel). After a resume rebuilt instance memory the objects are made again
//     (Nv30GdBackend::objects_lost) and the start-up is sent again before the next submit.
//   - Buffers and images: Nv30BufferManager buffers. A buffer's contents are kept in a CPU shadow that unmap()/write() copy to the buffer
//     (VRAM through BAR1, GART pages directly). Colour images are B8G8R8A8Unorm (RT A8R8G8B8, texel A8R8G8B8) or R8G8B8A8Unorm (RT A8B8G8R8,
//     texel A8R8G8B8 with red and blue exchanged by the texture swizzle); depth images are D32Float stored as Z24S8 (the hardware has no
//     32-bit depth: 24 bits of precision, the stencil plane cleared with the depth and never tested). A sampled image with power-of-two
//     sides that is not presented is stored swizzled (both families' normalised textures), every other image linear with a 64-byte
//     pitch; a Rankine linear texture takes unnormalized coordinates only (section 11), so Rankine refuses a sampled image that is not of
//     power-of-two size.
//   - Shaders: TGSI through Nv30ShaderBackend. CONST[n] of both stages is push-constant row n. The vertex program is uploaded at slot 0
//     with its constant image at constant 0 whenever the pipeline or the constants change; the fragment program is copied, with its inline
//     constants written for the draw's push constants, into a VRAM arena (FP_ACTIVE_PROGRAM, DMA0 = VRAM) and bound again (section 11:
//     a program whose memory changed must be bound again).
//   - Command buffers: recorded by graphics::CommandRecorder, translated at submit() into method headers kept in memory and checked as a
//     whole first, then sent to the kernel channel and fenced (SET_REFERENCE); submit() waits for the fence. Only when the fragment arena
//     fills in the middle of a command buffer is the part so far sent, fenced and waited for, so that the arena can be reused; a refusal
//     after that leaves the earlier part executed. Every buffer the commands use is placed (render targets in VRAM; textures, vertex and
//     index buffers in VRAM or the GART), pinned for the submit and marked used by its fence.
//   - Present: an M2MF copy of a B8G8R8A8 present image into the scanout the display shows (VRAM from offset 0, Nv30DisplayDevice), the
//     smaller of the two sizes, fenced and waited for.
//
// What it takes (DeviceInfo): triangle, line and point lists, indexed (16- and 32-bit; from memory on the 0x4097 class, inline on the
// others with the vertex offset added on the CPU) or not, one instance; one to color_targets() (2 Rankine, 4 Curie) colour targets of one
// format and one layout, and a depth target; depth test and write with every comparison; culling and winding; scissors; blending with
// every factor but the dual-source ones, every operation (Rankine: one operation for colour and alpha), the blend constant, the colour
// write mask; Float1-Float4 vertex attributes (stride below 256) from up to 8 vertex buffers, 16 attributes; 8 texture units of the
// colour formats with nearest or linear filters and repeat or clamp-to-edge addressing, one level; push constants up to
// kNv30GdConstantBytes. Conventions are Vulkan's: depth 0..1, +Y down (row 0 of an image is the top), winding judged on screen.
//
// Not thread-safe (ScheduledDevice serialises the calls); every call that touches the GPU or the buffer manager holds the backend's lock
// (Nv30Device::lock()). The interface header has float members that the AArch64 kernel (-mgeneral-regs-only) cannot compile: on AArch64
// this file is empty and no graphics_device() is offered. No floating point is computed here: floats are read as their bits and handled
// with emulation::softfloat.
#pragma once

#if !defined(__aarch64__)
#define NV30_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Buffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Render.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30ShaderCompiler.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_nv30 {

class Nv30Device;

inline constexpr uint32_t kNv30GdMaxDimension = kNv30MaxSurfaceSize;
inline constexpr uint32_t kNv30GdConstantRows = 64;                       // push-constant rows (CONST[0..63])
inline constexpr uint32_t kNv30GdConstantBytes = kNv30GdConstantRows * 16;
inline constexpr uint32_t kNv30GdTextureUnits = 8;
inline constexpr uint32_t kNv30GdVaryings = 8;                            // GENERIC[0..7]: texture coordinates on both families
inline constexpr uint32_t kNv30GdVertexBuffers = 8;
inline constexpr uint64_t kNv30GdArenaBytes = 256 * 1024;                 // fragment programs of one batch
inline constexpr uint32_t kNv30GdFpAlignment = 64;                        // where each fragment program copy starts in the arena

// The handles of the device's objects in the kernel channel's RAMHT.
inline constexpr uint32_t kNv30GdHandle3d = 0xbeef3d97;
inline constexpr uint32_t kNv30GdHandleNull = 0xbeef0030;
inline constexpr uint32_t kNv30GdHandleNotify = 0xbeef0101;
inline constexpr uint32_t kNv30GdHandleFence = 0xbeef0102;
inline constexpr uint32_t kNv30GdHandleQuery = 0xbeef0103;
// Where the notifiers lie in the device's notifier page (section 11: the fence notifier first, 4 KiB aligned; the query notifier 4096 - 128).
inline constexpr uint32_t kNv30GdFenceOffset = 0, kNv30GdFenceBytes = 32;
inline constexpr uint32_t kNv30GdNotifyOffset = 32, kNv30GdNotifyBytes = 32;
inline constexpr uint32_t kNv30GdQueryOffset = 128, kNv30GdQueryBytes = 4096 - 128;

// What the device was given to show presented images in: a linear XRGB8888 picture at `offset` in VRAM.
struct Nv30GdScanout {
  uint32_t offset = 0;
  uint32_t pitch = 0;
  uint32_t width = 0, height = 0;
};

// The objects the device's 3D object uses.
struct Nv30GdObjects {
  uint32_t three_d = 0;    // the 3D object's handle
  Nv30DmaHandles dma;      // VRAM and GART (the channel's), null, notify, fence, query
};

// The GPU side of the device: the kernel channel, the objects in its RAMHT, the buffer manager and the display's scanout.
class Nv30GdBackend {
 public:
  // Creates the 3D object (the chip's class) and its DMA objects, named in the channel's RAMHT. Whatever failed is undone.
  [[nodiscard]] virtual Nv30Status open_objects(Nv30GdObjects* out) = 0;
  // Removes them (after the GPU finished with them).
  virtual void close_objects() = 0;
  // The objects are gone without close_objects() (instance memory was rebuilt by a resume): open_objects() again.
  virtual bool objects_lost() = 0;
  // Null while the device does not run (suspended, stopped).
  virtual Nv30BufferManager* buffers() = 0;
  // The manager while the device runs or is suspended (a buffer freed during a suspend leaves it all the same); null once stopped.
  virtual Nv30BufferManager* kept_buffers() = 0;
  virtual INv30MethodSink* sink() = 0;
  [[nodiscard]] virtual Nv30Status copy(const Nv30Copy& copy) = 0;
  // SET_REFERENCE and kick: `*sequence` is what wait() takes.
  [[nodiscard]] virtual Nv30Status fence(uint32_t* sequence) = 0;
  [[nodiscard]] virtual Nv30Status wait(uint32_t sequence) = 0;
  // The picture the display shows (false: none, present() refuses).
  virtual bool scanout(Nv30GdScanout* out) = 0;
  // The lock around the channel, the objects and the buffers (null: the caller serialises).
  virtual kernel::Mutex* lock() = 0;

 protected:
  Nv30GdBackend() = default;
  ~Nv30GdBackend() = default;
};

// Nv30GdBackend over a running Nv30Device: its kernel channel, objects, GART and buffer manager; the scanout of `display` (the unit's
// Nv30DisplayDevice: VRAM from offset 0 at Nv30DisplayDevice::pitch_for of its mode's width), when there is one.
class Nv30DeviceGdBackend final : public Nv30GdBackend {
 public:
  explicit Nv30DeviceGdBackend(Nv30Device& device) : device_(device) {}
  ~Nv30DeviceGdBackend();
  Nv30DeviceGdBackend(const Nv30DeviceGdBackend&) = delete;
  Nv30DeviceGdBackend& operator=(const Nv30DeviceGdBackend&) = delete;
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }

  Nv30Status open_objects(Nv30GdObjects* out) override;
  void close_objects() override;
  bool objects_lost() override;
  Nv30BufferManager* buffers() override;
  Nv30BufferManager* kept_buffers() override;
  INv30MethodSink* sink() override;
  Nv30Status copy(const Nv30Copy& copy) override;
  Nv30Status fence(uint32_t* sequence) override;
  Nv30Status wait(uint32_t sequence) override;
  bool scanout(Nv30GdScanout* out) override;
  kernel::Mutex* lock() override;

 private:
  struct Made {
    uint32_t handle = 0, instance = 0, bytes = 0;
  };
  // Forgets the objects without touching instance memory (it was rebuilt: the instances may belong to others now).
  void forget();

  Nv30Device& device_;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
  Optional<Nv30ChannelMethods> methods_;
  Nv30Buffer* notifiers_ = nullptr;   // the pinned GART page of the notifiers
  Made made_[5];
  uint32_t made_count_ = 0;
};

// Why the last submit() (or present()) failed.
enum class Nv30GdFailure : uint8_t {
  None = 0,
  NotRecorded,     // not one of this device's command buffers, or its recording failed
  BadPass,         // no target, targets of different sizes, formats or layouts, a target not of this device, too many targets
  BadDraw,         // a draw outside a pass, without a pipeline or a vertex buffer, a pipeline wanting more targets than the pass has
  StateRefused,    // a state the methods cannot hold (an offset beyond 28 bits, an index outside the range, a viewport that is empty)
  TextureRefused,  // a unit the fragment program samples has no image, an image a texture unit cannot take
  Unsupported,     // a command whose feature the device does not offer (queries, compute, copies, resolves, instancing, ...)
  OutOfMemory,
  Placement,       // a buffer could not be placed where the GPU reads it
  NotRunning,      // the device is suspended or stopped, or its objects could not be made again
  ChannelFailed,   // the channel did not take the methods or the fence did not come
};
const char* nv30_gd_failure_name(Nv30GdFailure failure);

// Method headers kept in memory (one word per header: method | subchannel << 13 | non-incrementing << 16 | count << 17, then the data),
// checked as the kernel channel checks them, and sent later in order.
class Nv30GdStream final : public INv30MethodSink {
 public:
  explicit Nv30GdStream(allocators::IAllocator& allocator) : words_(allocator) {}
  [[nodiscard]] Nv30Status method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) override {
    return add(subchannel, method, data, false);
  }
  [[nodiscard]] Nv30Status method_repeat(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) override {
    return add(subchannel, method, data, true);
  }
  // Sends every header to `sink` in order; the first failure stops it.
  [[nodiscard]] Nv30Status replay(INv30MethodSink& sink) const;
  bool empty() const { return words_.count() == 0; }
  uint64_t words() const { return words_.count(); }
  void clear() { words_.clear(); }

 private:
  [[nodiscard]] Nv30Status add(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data, bool repeat);
  List<uint32_t> words_;
};

class Nv30GdBuffer;
class Nv30GdImage;
class Nv30GdShader;
class Nv30GdPipeline;
class Nv30GdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class Nv30GraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  // `arena_bytes`: the fragment-program arena (smaller values let the tests reach the mid-submit flush).
  Nv30GraphicsDevice(allocators::IAllocator& allocator, const Nv30Chip& chip, Nv30GdBackend& backend, uint64_t arena_bytes = kNv30GdArenaBytes);
  ~Nv30GraphicsDevice();
  Nv30GraphicsDevice(const Nv30GraphicsDevice&) = delete;
  Nv30GraphicsDevice& operator=(const Nv30GraphicsDevice&) = delete;

  // Makes the objects, sends the binding and the start-up sequence, allocates the arena. False (nothing kept) when a step fails.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kNv30GdMaxDimension; }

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

  // --- For the tests and the log.
  Nv30GdFailure failure() const { return failure_; }
  uint64_t submits() const { return submits_; }
  uint64_t batches() const { return batches_; }          // fenced parts sent (more than submits when the arena filled)
  const char* last_shader_message() const { return shader_message_; }
  const Nv30RenderFamily& family() const { return family_; }
  const Nv30Buffer* buffer_of(const graphics::IBuffer* buffer) const;
  const Nv30Buffer* buffer_of(const graphics::IImage* image) const;
  const Nv30Buffer* arena() const { return arena_; }

 private:
  struct Draw;
  struct Pass;
  friend class Nv30GdBuffer;
  friend class Nv30GdImage;

  bool fail(Nv30GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == Nv30GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  [[nodiscard]] bool open_and_start();
  void release();
  // Places `b` in one of `domains` and pins it for the current submit (once per submit).
  [[nodiscard]] bool use(Nv30Buffer* b, uint8_t domains);
  void unpin_used(bool fenced, uint32_t sequence);
  [[nodiscard]] bool translate(const Nv30GdCommands& commands);
  [[nodiscard]] bool begin_pass(Pass& p, const graphics::RenderPassBegin& pass);
  [[nodiscard]] bool emit_draw(Pass& p, Draw& d, const graphics::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool emit_pipeline(const Nv30GdPipeline& pipeline, const Pass& p);
  [[nodiscard]] bool emit_vertex_constants(const Nv30GdPipeline& pipeline, ConstByteView constants);
  [[nodiscard]] bool emit_fragment_program(const Nv30GdPipeline& pipeline, ConstByteView constants);
  [[nodiscard]] bool emit_textures(const Nv30GdPipeline& pipeline, Draw& d);
  [[nodiscard]] bool emit_viewport(const Pass& p, const Draw& d);
  [[nodiscard]] bool emit_vertices(const Nv30GdPipeline& pipeline, const Draw& d);
  // Sends the methods collected so far, fences and waits.
  [[nodiscard]] bool flush(uint32_t* sequence);

  allocators::IAllocator& allocator_;
  Nv30Chip chip_;
  Nv30RenderFamily family_;
  Nv30GdBackend& backend_;
  Nv30ShaderBackend compiler_;
  uint64_t arena_bytes_;
  bool ready_ = false;
  FixedString<48> name_;

  Nv30GdObjects objects_{};
  Nv30Buffer* arena_ = nullptr;
  uint64_t arena_used_ = 0;
  Nv30GdStream stream_;
  List<Nv30Buffer*> used_;
  uint64_t submit_stamp_ = 0;
  List<uint8_t> scratch_;            // a fragment program being written
  uint32_t constant_words_[kNv30GdConstantRows * 4] = {};

  // What the stream has set already (reset at each submit: every submit sets its whole state).
  const Nv30GdShader* loaded_vs_ = nullptr;
  const Nv30GdPipeline* state_pipeline_ = nullptr;
  uint32_t textures_enabled_ = 0;

  Hive<Nv30GdBuffer> buffers_;
  Hive<Nv30GdImage> images_;
  Hive<Nv30GdShader> shaders_;
  Hive<Nv30GdPipeline> pipelines_;
  Hive<Nv30GdCommands> recorders_;
  Nv30GdFailure failure_ = Nv30GdFailure::None;
  uint32_t failure_line_ = 0;
  uint64_t submits_ = 0, batches_ = 0;
  const char* shader_message_ = "";
};

}  // namespace hardware::nv_nv30

#endif  // !__aarch64__
