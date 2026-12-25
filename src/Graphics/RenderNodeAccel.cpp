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

// What a RenderNode does to find and use a 3D engine on its GPU. Apart from RenderNode.cpp so that the rest of the node (and what is built on it) can be
// built without the virgl and SVGA3D devices and the drivers under them.
#include "Graphics/RenderNode.hpp"
#include <new>
#include "Graphics/Graphics3D/BuiltinShaders.hpp"
#include "Graphics/Graphics3D/IntelGen9/IntelRenderStack.hpp"
#include "Graphics/Graphics3D/Venus/KernelVulkanOs.hpp"
#include "Graphics/Graphics3D/Venus/VenusDevice.hpp"
#include "BootLog.hpp"
#ifdef TCOS_AMD_VEGAM
#include "Graphics/Graphics3D/Vega/VegaGraphicsDevice.hpp"
#endif
#include "Graphics/Graphics3D/Gfx11/Gfx11GraphicsDevice.hpp"
#include "Graphics/Graphics3D/Gfx11/Gfx11HybridDevice.hpp"

namespace graphics {

bool RenderNode::set_gfx11_display(hardware::IGraphicsProcessingUnit* display) {
  if (!gfx11_device_) [[unlikely]] return false;
  gfx11_device_->set_display(display);
  return true;
}

uint64_t RenderNode::gfx11_engine_draws() const { return gfx11_device_ ? gfx11_device_->engine_draws() : 0; }

void RenderNode::build_accelerated(hardware::VirtioGpu* virtio, hardware::VmwareSvgaGpu* svga, hardware::IntelGpu* intel, hardware::AmdVegaM* vega, hardware::AmdGfx11Rings* gfx11,
                                   allocators::IAllocator& allocator, bool allow_acceleration, bool allow_intel_render) {
  if (!allow_acceleration) {
    reason_ = "acceleration was switched off";
  } else if (virtio) {
    if (!virtio->has_3d()) {
      reason_ = "virtio-gpu without virgl (start QEMU with virtio-gpu-gl and a gl display)";
    } else {
      // The host's Vulkan (Venus) when the device offers it and the Venus device can stand in for virgl; virgl otherwise. TCOS_GPU_BACKEND (CMake: AUTO, VENUS,
      // VIRGL) forces one for testing: VENUS takes the Venus device whenever it works, whatever virgl would do that it does not.
      venus::set_kernel_vulkan_allocator(allocator);
#if !defined(TCOS_GPU_BACKEND_VIRGL)
      if (tcos_kernel_vulkan_available()) build_venus(*virtio, allocator);
#endif
      if (!venus_device_) {
        VirglDevice* device = new (virgl_storage_) VirglDevice(*virtio);
        if (self_test(*device)) {
          gpu_device_ = device;
          active_ = device;
        } else {
          device->~VirglDevice();
          reason_ = "the virgl device failed its self-test";
        }
      }
    }
  } else if (svga) {
    if (!svga->has_3d()) {
      reason_ = "VMware SVGA adapter without a 3D engine (enable 3D acceleration in the VM settings)";
    } else {
      SvgaDevice* device = new (svga_storage_) SvgaDevice(*svga, allocator);
      if (device->initialize() && self_test(*device) && drawing_test(*device)) {
        gpu_device_ = device;
        active_ = device;
        svga_ = true;
      } else {
        device->~SvgaDevice();
        reason_ = "SVGA3D did not draw the test picture correctly";
      }
    }
#ifdef TCOS_AMD_VEGAM
  } else if (vega) {
    // The graphics engine of the Radeon RX Vega M, on the strength of its own tests: it must create every kind of object and draw the test picture, or the CPU renderer stays.
    void* memory = allocator.allocate(sizeof(VegaGraphicsDevice));
    VegaGraphicsDevice* device = memory ? new (memory) VegaGraphicsDevice(allocator, *vega) : nullptr;
    if (device && device->usable() && self_test(*device) && drawing_test(*device)) {
      gpu_device_ = device;
      active_ = device;
      vega_device_ = device;
      vega_allocator_ = &allocator;
    } else {
      reason_ = device && !device->usable() ? "the Vega M has no room for draws" : "the Vega M graphics engine did not draw the test picture";   // (before the device is gone)
      if (device) {
        device->~VegaGraphicsDevice();
        allocator.deallocate(device);
      }
    }
#else
    (void)vega;
#endif
  } else if (gfx11) {
    // The graphics engine of a Strix Halo APU, on the strength of its own tests. First the engine alone (Gfx11GraphicsDevice): it must create
    // every kind of object and draw the test picture. Then the node's device: the CPU renderer with the engine drawing the draws it can
    // (Gfx11HybridDevice), which must pass the same tests with the test picture drawn by the engine, not by the CPU. Otherwise the CPU renderer
    // stays. (The engine's own device is gone before the node's is made: the two would share its rings.)
    bool engine_ok = false;
    {
      void* memory = allocator.allocate(sizeof(Gfx11GraphicsDevice));
      Gfx11GraphicsDevice* engine = memory ? new (memory) Gfx11GraphicsDevice(allocator, *gfx11) : nullptr;
      engine_ok = engine && engine->usable() && self_test(*engine) && drawing_test(*engine);
      if (!engine_ok) {
        reason_text_.assign("the Strix Halo engine did not draw the test picture");
        if (engine && *engine->last_error()) {
          reason_text_.append(": ");
          reason_text_.append(engine->last_error());
        }
        reason_ = reason_text_.c_str();
      }
      if (engine) {
        engine->~Gfx11GraphicsDevice();
        allocator.deallocate(engine);
      }
    }
    if (engine_ok) {
      void* memory = allocator.allocate(sizeof(Gfx11HybridDevice));
      Gfx11HybridDevice* device = memory ? new (memory) Gfx11HybridDevice(allocator, *gfx11) : nullptr;
      const uint64_t before = device ? device->engine_draws() : 0;
      if (device && device->usable() && self_test(*device) && drawing_test(*device) && device->engine_draws() > before) {
        gpu_device_ = device;
        active_ = device;
        gfx11_device_ = device;
        gfx11_allocator_ = &allocator;
        gfx11_rings_ = gfx11;
      } else {
        reason_text_.assign("the Strix Halo engine did not draw the CPU renderer's test picture");
        if (device && *device->offload().last_decline()) {
          reason_text_.append(": ");
          reason_text_.append(device->offload().last_decline());
        }
        reason_ = reason_text_.c_str();
        if (device) {
          device->~Gfx11HybridDevice();
          allocator.deallocate(device);
        }
      }
    }
  } else if (intel && allow_intel_render) {
    // The render engine of the Intel GPU, on the strength of its own test: the device must draw the test picture, or the CPU renderer stays.
    void* memory = allocator.allocate(sizeof(IntelRenderStack));
    IntelRenderStack* stack = memory ? new (memory) IntelRenderStack(allocator, gpu_) : nullptr;
    if (stack && stack->initialize(*intel) && self_test(stack->device()) && drawing_test(stack->device())) {
      gpu_device_ = &stack->device();
      active_ = gpu_device_;
      intel_stack_ = stack;
      intel_allocator_ = &allocator;
    } else {
      if (stack) {
        stack->~IntelRenderStack();
        allocator.deallocate(stack);
      }
      reason_ = "the Intel render engine did not start or did not draw the test picture";
    }
  } else if (intel) {
    reason_ = "the Intel render engine is off (built with TCOS_INTEL_RENDER=OFF)";
  } else {
    reason_text_.assign("the display adapter has no 3D driver: ");
    reason_text_.append(gpu_ ? gpu_->name() : "none");
    reason_ = reason_text_.c_str();
  }
  if (gpu_device_) {
    raw_device_ = gpu_device_;
    locked_ = new (locked_storage_) ScheduledDevice(*raw_device_, allocator);
    gpu_device_ = locked_;
    active_ = locked_;
  }
}

// The Venus device: made, tested, and (AUTO) kept only if it does all that the virgl device on the same host would - every feature, every limit - so that taking
// it costs no caller anything. The verdict is in the boot log.
void RenderNode::build_venus(hardware::VirtioGpu& virtio, allocators::IAllocator& allocator) {
  void* memory = allocator.allocate_aligned(sizeof(VenusDevice), alignof(VenusDevice));
  if (!memory) return;
  auto account = [](void* context, int64_t bytes) {   // (the virtio-gpu's video memory figure: what DXGI and the task manager show)
    hardware::VirtioGpu& gpu = *static_cast<hardware::VirtioGpu*>(context);
    if (bytes >= 0) gpu.add_resource_bytes(static_cast<uint64_t>(bytes));
    else gpu.remove_resource_bytes(static_cast<uint64_t>(-bytes));
  };
  VenusDevice* device = new (memory) VenusDevice(allocator, virtio, account, &virtio);
  bootlog::Entry e(bootlog::Level::Diagnostic, "GPU");
  bool use = false;
  if (!device->initialize()) {
    e.text("Venus: the host's Vulkan device did not open; virgl");
  } else if (!self_test(*device) || !drawing_test(*device)) {
    e.text("Venus: ").text(device->context().properties().deviceName).text(" did not draw the test picture; virgl");
  } else {
    e.text("Venus on ").text(device->context().properties().deviceName).text(" (").text(device->context().driver_name()).text(")");
#if defined(TCOS_GPU_BACKEND_VENUS)
    use = true;
    e.text(": chosen (TCOS_GPU_BACKEND=VENUS)");
#else
    // (what virgl would offer: a virgl device made for the comparison and given back)
    VirglDevice* virgl = new (virgl_storage_) VirglDevice(virtio);
    const DeviceInfo want = virgl->info(), have = device->info();
    // (the constants a draw may have: the larger of the push block and DeviceLimits::shader_constant_bytes)
    auto constant_bytes = [](const DeviceInfo& i) { return i.limits.shader_constant_bytes > i.max_push_constant_bytes ? i.limits.shader_constant_bytes : i.max_push_constant_bytes; };
    virgl->~VirglDevice();
    const uint32_t missing = want.features & ~have.features, missing2 = want.features2 & ~have.features2;
    const bool limits = have.limits.texture_units >= want.limits.texture_units && have.limits.vertex_attributes >= want.limits.vertex_attributes &&
                        have.limits.varyings >= want.limits.varyings && have.limits.color_targets >= want.limits.color_targets &&
                        have.limits.vertex_buffers >= want.limits.vertex_buffers && have.limits.control_varyings >= want.limits.control_varyings &&
                        (want.sample_counts & ~have.sample_counts) == 0 && have.max_push_constant_bytes >= want.max_push_constant_bytes &&
                        constant_bytes(have) >= constant_bytes(want) && (have.limits.depth_bias || !want.limits.depth_bias) &&
                        (have.limits.sampled_depth || !want.limits.sampled_depth) && (have.limits.stencil || !want.limits.stencil);   // (the GL translator's)
    const uint32_t gaps = device->parity_gaps();   // (host extensions the device needs to do those features as virgl does)
    use = !missing && !missing2 && limits && !gaps;
    if (use) e.text(": chosen (it does everything virgl does here)");
    else
      e.text(": virgl kept (Venus lacks features ").hex(missing).text(" / ").hex(missing2).text(limits ? "" : ", limits").text(", extensions ").hex(gaps)
          .text("; TCOS_GPU_BACKEND=VENUS forces it)");
#endif
  }
  if (!use) {
    device->~VenusDevice();
    allocator.deallocate(memory);
    return;
  }
  venus_device_ = device;
  venus_allocator_ = &allocator;
  gpu_device_ = device;
  active_ = device;
}

void RenderNode::destroy_accelerated() {
  if (locked_) locked_->~ScheduledDevice();
  if (venus_device_) {   // (after the locked wrapper that points to it)
    venus_device_->~VenusDevice();
    venus_allocator_->deallocate(venus_device_);
    venus_device_ = nullptr;
    raw_device_ = nullptr;
  }
  if (raw_device_ && !intel_stack_ && !vega_device_ && !gfx11_device_) {
    if (svga_) static_cast<SvgaDevice*>(raw_device_)->~SvgaDevice();
    else static_cast<VirglDevice*>(raw_device_)->~VirglDevice();
  }
#ifdef TCOS_AMD_VEGAM
  if (vega_device_) {   // (after the locked wrapper that points to it)
    vega_device_->~VegaGraphicsDevice();
    vega_allocator_->deallocate(vega_device_);
    vega_device_ = nullptr;
  }
#endif
  if (gfx11_device_) {   // (after the locked wrapper that points to it)
    gfx11_device_->~Gfx11HybridDevice();
    gfx11_allocator_->deallocate(gfx11_device_);
    gfx11_device_ = nullptr;
  }
  if (intel_stack_) {   // (after the locked wrapper that points into it)
    intel_stack_->~IntelRenderStack();
    intel_allocator_->deallocate(intel_stack_);
    intel_stack_ = nullptr;
  }
}

// Builds every kind of object once; a driver stack that cannot is not used.
bool RenderNode::self_test(IGraphicsDevice& device) {
  IShaderModule* vs = device.create_shader_module(colored_vertex_shader());
  IShaderModule* fs = device.create_shader_module(colored_fragment_shader());
  IImage* image = device.create_image({{16, 16}, Format::B8G8R8A8Unorm, kImageColorAttachment});
  IBuffer* buffer = device.create_buffer(64, kBufferVertex);
  GraphicsPipelineDesc desc;
  describe_colored_pipeline(&desc);
  desc.vertex_shader = vs;
  desc.fragment_shader = fs;
  IPipeline* pipeline = vs && fs ? device.create_graphics_pipeline(desc) : nullptr;
  const bool ok = vs && fs && image && buffer && pipeline;
  if (pipeline) device.destroy_pipeline(pipeline);
  if (buffer) device.destroy_buffer(buffer);
  if (image) device.destroy_image(image);
  if (fs) device.destroy_shader_module(fs);
  if (vs) device.destroy_shader_module(vs);
  return ok;
}

bool RenderNode::drawing_test(IGraphicsDevice& device) {
  constexpr uint32_t kSize = 16;
  IShaderModule* vs = device.create_shader_module(colored_vertex_shader());
  IShaderModule* fs = device.create_shader_module(colored_fragment_shader());
  IImage* image = device.create_image({{kSize, kSize}, Format::B8G8R8A8Unorm, kImageColorAttachment});
  IBuffer* buffer = device.create_buffer(sizeof(ColoredVertex) * 3, kBufferVertex);
  ICommandBuffer* commands = device.create_command_buffer();
  GraphicsPipelineDesc desc;
  describe_colored_pipeline(&desc);
  desc.vertex_shader = vs;
  desc.fragment_shader = fs;
  desc.cull_mode = CullMode::None;
  IPipeline* pipeline = vs && fs ? device.create_graphics_pipeline(desc) : nullptr;
  bool ok = false;
  if (pipeline && image && buffer && commands) {
    // One big red triangle that covers the whole target; the matrix is the identity (its columns are the constants).
    ByteView memory = buffer->map();
    ColoredVertex* v = reinterpret_cast<ColoredVertex*>(memory.data());
    const float corners[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    for (int i = 0; i < 3; ++i) {
      v[i].position[0] = corners[i][0];
      v[i].position[1] = corners[i][1];
      v[i].position[2] = 0.5f;
      v[i].color[0] = 1; v[i].color[1] = 0; v[i].color[2] = 0; v[i].color[3] = 1;
    }
    buffer->unmap();
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    RenderPassBegin pass;
    pass.color = image;
    pass.clear_color_value = {0, 0, 1, 1};   // blue where nothing is drawn
    commands->begin();
    commands->begin_render_pass(pass);
    commands->bind_pipeline(pipeline);
    commands->bind_vertex_buffer(buffer);
    commands->push_constants(identity, sizeof identity);
    commands->draw(3);
    commands->end_render_pass();
    uint32_t pixels[kSize * kSize] = {};
    ok = commands->end() && device.submit(commands) && image->read_pixels(ArrayView<uint32_t>(pixels, kSize * kSize)) &&
         (pixels[(kSize / 2) * kSize + kSize / 2] & 0x00FFFFFF) == 0x00FF0000 && (pixels[0] & 0x00FFFFFF) == 0x00FF0000;
  }
  if (commands) device.destroy_command_buffer(commands);
  if (pipeline) device.destroy_pipeline(pipeline);
  if (buffer) device.destroy_buffer(buffer);
  if (image) device.destroy_image(image);
  if (fs) device.destroy_shader_module(fs);
  if (vs) device.destroy_shader_module(vs);
  return ok;
}

namespace {

// One render pass on `device`: `vertices` (3 a triangle) with `pipeline` into `target`, cleared first to `clear`; texture unit 0 is `texture` if
// one is given (point sampling). The matrix is the identity.
template <class Vertex>
bool draw_once(IGraphicsDevice& device, IPipeline* pipeline, IImage* target, IBuffer* buffer, const Vertex* vertices, uint32_t count, IImage* texture,
               Vec4 clear) {
  ByteView memory = buffer->map();
  if (memory.size() < sizeof(Vertex) * count) [[unlikely]] return false;
  memory.subview(0, sizeof(Vertex) * count).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(vertices), sizeof(Vertex) * count));
  buffer->unmap();
  ICommandBuffer* commands = device.create_command_buffer();
  if (!commands) [[unlikely]] return false;
  const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  RenderPassBegin pass;
  pass.color = target;
  pass.clear_color_value = clear;
  commands->begin();
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(buffer);
  if (texture) {
    SamplerDesc sampler;
    sampler.filter = Filter::Nearest;
    commands->bind_texture(0, texture, sampler);
  }
  commands->push_constants(identity, sizeof identity);
  commands->draw(count);
  commands->end_render_pass();
  const bool ok = commands->end() && device.submit(commands);
  device.destroy_command_buffer(commands);
  return ok;
}

bool near(uint32_t a, uint32_t b) {
  for (uint32_t shift = 0; shift < 32; shift += 8) {
    const int32_t d = static_cast<int32_t>(a >> shift & 0xFF) - static_cast<int32_t>(b >> shift & 0xFF);
    if (d > 1 || d < -1) return false;
  }
  return true;
}

}  // namespace

// Draws through the node's device (so through the CPU renderer's offer of each draw, as a program's draws go): a colour into targets of each
// byte order in video memory, a texture in video memory sampled texel for texel, then kTimedDraws draws each into a screen-sized target in
// video memory and into one of a width the engine cannot use in place (copied).
RenderNode::Gfx11InPlaceCheck RenderNode::check_gfx11_in_place() {
  Gfx11InPlaceCheck c;
  if (!gfx11_device_ || !gfx11_rings_ || !gfx11_rings_->image_heap() || !gpu_device_) return c;
  c.ran = true;
  IGraphicsDevice& device = *gpu_device_;
  const hardware::AmdGfx11Rings::RenderStats before = gfx11_rings_->render_stats();
  IShaderModule* cvs = device.create_shader_module(colored_vertex_shader());
  IShaderModule* cfs = device.create_shader_module(colored_fragment_shader());
  IShaderModule* tvs = device.create_shader_module(textured_vertex_shader());
  IShaderModule* tfs = device.create_shader_module(textured_fragment_shader());
  GraphicsPipelineDesc colored;
  describe_colored_pipeline(&colored);
  colored.vertex_shader = cvs, colored.fragment_shader = cfs, colored.cull_mode = CullMode::None;
  GraphicsPipelineDesc textured;
  describe_textured_pipeline(&textured);
  textured.vertex_shader = tvs, textured.fragment_shader = tfs, textured.cull_mode = CullMode::None;
  IPipeline* cp = cvs && cfs ? device.create_graphics_pipeline(colored) : nullptr;
  IPipeline* tp = tvs && tfs ? device.create_graphics_pipeline(textured) : nullptr;
  IBuffer* buffer = device.create_buffer(sizeof(TexturedVertex) * 6 + sizeof(ColoredVertex) * 3, kBufferVertex);
  // (the colour 1, 0.5, 0.25, 1: 0xFFFF8040 within a step, each channel told apart, so a swap of red and blue shows)
  constexpr uint32_t kExpected = 0xFFFF8040u;
  ColoredVertex tri[3];
  const float corners[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
  for (int i = 0; i < 3; ++i) {
    tri[i].position[0] = corners[i][0], tri[i].position[1] = corners[i][1], tri[i].position[2] = 0.5f;
    tri[i].color[0] = 1, tri[i].color[1] = 0.5f, tri[i].color[2] = 0.25f, tri[i].color[3] = 1;
  }
  uint32_t which = 0;
  auto colour_into = [&](Format format, uint32_t width, uint32_t height, uint32_t draws, uint64_t* us, bool* ok) {
    const uint32_t slot = which++ & 3;
    IImage* image = device.create_image({{width, height}, format, kImageColorAttachment});
    if (!image || !cp || !buffer) {
      if (image) device.destroy_image(image);
      return;
    }
    const uint64_t began = gfx11_rings_->now_us();
    bool drew = true;
    for (uint32_t k = 0; k < draws && drew; ++k) drew = draw_once(device, cp, image, buffer, tri, 3, nullptr, {0, 0, 1, 1});
    if (us && draws) *us = (gfx11_rings_->now_us() - began) / draws;
    c.drew[slot] = drew;
    // (three pixels: a corner, the centre, the far corner)
    uint32_t got[3] = {};
    ByteBuffer pixels(*gfx11_allocator_);
    if (drew && pixels.put_zeros(uint64_t{width} * height * 4)) {
      ArrayView<uint32_t> view(reinterpret_cast<uint32_t*>(pixels.writable_view().data()), uint64_t{width} * height);
      if (image->read_pixels(view)) {
        got[0] = view[0], got[1] = view[uint64_t{height / 2} * width + width / 2], got[2] = view[uint64_t{width} * height - 1];
        for (uint32_t k = 0; k < 3; ++k) c.seen[slot][k] = got[k];
        *ok = near(got[0], kExpected) && near(got[1], kExpected) && near(got[2], kExpected);
      }
    }
    device.destroy_image(image);
  };
  // The coverage maps: one triangle each, cleared to blue first.
  {
    struct Case {
      uint32_t width, height;
      float corners[3][2];
    };
    const Case cases[Gfx11InPlaceCheck::kMapCases] = {
        {128, 64, {{-1, -1}, {3, -1}, {-1, 3}}},     // the big triangle (in place)
        {128, 64, {{-1, -1}, {1, -1}, {-1, 1}}},     // the half inside the target (in place)
        {64, 64, {{-1, -1}, {3, -1}, {-1, 3}}},      // the big triangle on a square (in place)
        {120, 64, {{-1, -1}, {3, -1}, {-1, 3}}},     // the big triangle, copied
        {128, 64, {{-1, 3}, {3, -1}, {-1, -1}}},     // the big triangle, its vertices the other way round
        {128, 64, {{1, 1}, {-1, 1}, {1, -1}}},       // the other half inside the target
    };
    for (uint32_t k = 0; k < Gfx11InPlaceCheck::kMapCases; ++k) {
      const Case& cs = cases[k];
      IImage* image = device.create_image({{cs.width, cs.height}, Format::B8G8R8A8Unorm, kImageColorAttachment});
      if (!image || !cp || !buffer) {
        if (image) device.destroy_image(image);
        continue;
      }
      ColoredVertex v[3];
      for (int i = 0; i < 3; ++i) {
        v[i] = tri[i];
        v[i].position[0] = cs.corners[i][0], v[i].position[1] = cs.corners[i][1];
      }
      ByteBuffer pixels(*gfx11_allocator_);
      if (draw_once(device, cp, image, buffer, v, 3, nullptr, {0, 0, 1, 1}) && pixels.put_zeros(uint64_t{cs.width} * cs.height * 4)) {
        ArrayView<uint32_t> view(reinterpret_cast<uint32_t*>(pixels.writable_view().data()), uint64_t{cs.width} * cs.height);
        if (image->read_pixels(view)) {
          c.mapped[k] = true;
          for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 16; ++x) {
              const uint32_t px = x * cs.width / 16 + cs.width / 32, py = y * cs.height / 8 + cs.height / 16;
              if (near(view[uint64_t{py} * cs.width + px], kExpected)) c.maps[k][y] |= static_cast<uint16_t>(1u << x);
            }
        }
      }
      device.destroy_image(image);
    }
  }
  colour_into(Format::B8G8R8A8Unorm, 128, 64, 1, nullptr, &c.bgra_ok);
  colour_into(Format::R8G8B8A8Unorm, 128, 64, 1, nullptr, &c.rgba_ok);
  // The texture: 64 x 64 texels, each a colour of its own (x and y in red and green, x ^ y in blue), drawn by two triangles over a 64 x 64 target,
  // a pixel's centre on a texel's centre.
  {
    constexpr uint32_t kSide = 64;
    IImage* texture = device.create_image({{kSide, kSide}, Format::B8G8R8A8Unorm, kImageSampled});
    IImage* target = device.create_image({{kSide, kSide}, Format::B8G8R8A8Unorm, kImageColorAttachment});
    uint32_t texels[kSide * kSide];
    for (uint32_t y = 0; y < kSide; ++y)
      for (uint32_t x = 0; x < kSide; ++x) texels[y * kSide + x] = 0xFF000000u | (x * 4) << 16 | (y * 4) << 8 | ((x ^ y) * 4);
    const TexturedVertex quad[6] = {{{-1, -1, 0.5f}, {0, 0}}, {{1, -1, 0.5f}, {1, 0}}, {{-1, 1, 0.5f}, {0, 1}},
                                    {{1, -1, 0.5f}, {1, 0}}, {{1, 1, 0.5f}, {1, 1}}, {{-1, 1, 0.5f}, {0, 1}}};
    if (texture && target && tp && buffer && texture->write_pixels(ArrayView<const uint32_t>(texels, kSide * kSide)) &&
        draw_once(device, tp, target, buffer, quad, 6, texture, {0, 0, 0, 1})) {
      uint32_t got[kSide * kSide] = {};
      if (target->read_pixels(ArrayView<uint32_t>(got, kSide * kSide))) {
        for (uint32_t i = 0; i < kSide * kSide; ++i) c.texture_wrong += got[i] != texels[i];
        c.texture_ok = c.texture_wrong == 0;
      }
    }
    if (texture) device.destroy_image(texture);
    if (target) device.destroy_image(target);
  }
  bool big_ok = false;
  colour_into(Format::B8G8R8A8Unorm, 1920, 1080, kTimedDraws, &c.in_place_us, &big_ok);
  c.bgra_ok = c.bgra_ok && big_ok;
  const hardware::AmdGfx11Rings::RenderStats mid = gfx11_rings_->render_stats();
  colour_into(Format::B8G8R8A8Unorm, 1900, 1080, kTimedDraws, &c.copied_us, &c.copied_ok);
  const hardware::AmdGfx11Rings::RenderStats after = gfx11_rings_->render_stats();
  const uint64_t copied_draws = after.draws - mid.draws;
  if (copied_draws) {
    c.engine_us = (after.engine_us - mid.engine_us) / copied_draws;
    c.copy_in_us = (after.copy_in_us - mid.copy_in_us) / copied_draws;
    c.copy_out_us = (after.copy_out_us - mid.copy_out_us) / copied_draws;
  }
  c.targets_in_place = after.targets_in_place - before.targets_in_place;
  c.targets_copied = after.targets_copied - before.targets_copied;
  c.textures_in_place = after.textures_in_place - before.textures_in_place;
  c.textures_copied = after.textures_copied - before.textures_copied;
  if (buffer) device.destroy_buffer(buffer);
  if (tp) device.destroy_pipeline(tp);
  if (cp) device.destroy_pipeline(cp);
  IShaderModule* modules[] = {tfs, tvs, cfs, cvs};
  for (IShaderModule* m : modules)
    if (m) device.destroy_shader_module(m);
  return c;
}

}  // namespace graphics
