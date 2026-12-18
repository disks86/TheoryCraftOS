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

// The 3D back end of one GPU: the accelerated device if that GPU has a 3D engine we can drive and it passes its self-test (virgl on a virtio-gpu,
// SVGA3D on a VMware SVGA adapter), else the CPU renderer. SystemGraphics has one for the display GPU; GraphicsPool has one for each other GPU of
// the machine, so a frame can be rendered on any of them (see GraphicsPool).
#pragma once
#include "Graphics/Graphics3D/ScheduledDevice.hpp"
#include "Graphics/Graphics3D/Software/SoftwareDevice.hpp"
#include "Graphics/Graphics3D/Svga/SvgaDevice.hpp"
#include "Graphics/Graphics3D/Virgl/VirglDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/VmwareSvgaGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu.hpp"
#include "Utility/FixedString.hpp"

namespace hardware {
class IntelGpu;
class AmdVegaM;
class AmdGfx11Rings;
}

namespace graphics {

class IntelRenderStack;
class VegaGraphicsDevice;
class Gfx11HybridDevice;
class VenusDevice;

class RenderNode {
 public:
  // `gpu` is the display driver of the GPU (null if it has none: only the CPU renders then); `virtio` / `vmware` are the same driver when it is
  // one of those (they carry the 3D command channel). All must outlive this object. With `allow_acceleration` false the CPU renderer is used
  // even where a GPU device would work. `intel` is the same driver when it is an Intel one; its render engine is used only if `allow_intel_render` is true (the path
  // has not run on real hardware: the caller decides, see TCOS_INTEL_RENDER, which is on by default; the node's self-tests fall back to the CPU).
  // `vega` is a Radeon RX Vega M that is up (AmdVegaM::bring_up, with room for draws: Inputs::draw_area_bytes): its graphics engine is the 3D device when the node is built with
  // TCOS_AMD_VEGAM and the device draws the test picture. It runs each draw as a round trip to the card, so it is for a GPU that is not the display's (a node with no `gpu` of its own).
  // `gfx11` is the graphics engine of a Strix Halo APU that is up and drew its test triangle (AmdGfx11Device::draw_rings): when the engine's own device
  // (Gfx11GraphicsDevice) passes the same tests, the node's device is the CPU renderer with the engine drawing the draws it can (Gfx11HybridDevice). Each
  // engine draw is a round trip, so the node is one of its own beside the display's.
  RenderNode(hardware::IGraphicsProcessingUnit* gpu, hardware::VirtioGpu* virtio, hardware::VmwareSvgaGpu* vmware, allocators::IAllocator& allocator,
             bool allow_acceleration = true, hardware::IntelGpu* intel = nullptr, bool allow_intel_render = false, hardware::AmdVegaM* vega = nullptr,
             hardware::AmdGfx11Rings* gfx11 = nullptr);
  ~RenderNode();
  RenderNode(const RenderNode&) = delete;
  RenderNode& operator=(const RenderNode&) = delete;

  // The device to render 3D with: accelerated if it passed its self-test, else software.
  IGraphicsDevice& device() { return *active_; }
  bool accelerated() const { return active_ == gpu_device_; }
  // The accelerated device (through its lock), or nullptr.
  IGraphicsDevice* gpu_device() { return gpu_device_; }
  // Why the software device is in use, in a few words; empty when accelerated.
  const char* software_reason() const { return reason_; }
  IGraphicsDevice& software_device() { return software_; }
  hardware::IGraphicsProcessingUnit* gpu() { return gpu_; }
  // The screen the Strix Halo device presents on (Gfx11HybridDevice::set_display); false if the node has no such device.
  [[nodiscard]] bool set_gfx11_display(hardware::IGraphicsProcessingUnit* display);
  // The draws the Strix Halo engine has drawn for the node's device (0 without one).
  uint64_t gfx11_engine_draws() const;
  // Images in the Strix Halo's video memory, checked through the node's device: what was drawn in place and copied, whether the pixels came
  // out right (each byte order of target, and a texture sampled in place), and what a draw of a screen-sized target costs each way.
  struct Gfx11InPlaceCheck {
    bool ran = false;                 // the node has the device, and its images can be in video memory
    bool bgra_ok = false, rgba_ok = false, texture_ok = false, copied_ok = false;
    uint32_t texture_wrong = 0;       // texels of the in-place texture drawn wrong (of 64 x 64)
    uint32_t seen[4][3] = {};         // the corner, centre and far corner read back from each colour target (128 B8G8R8A8, 128 R8G8B8A8, 1920, 1900)
    bool drew[4] = {};                // its draws were all submitted
    // Where triangles land: kMapCases draws, each a 16 x 8 grid of the target's blocks, a bit set where the block's centre pixel has the
    // triangle's colour (row-major, bit x of maps[case][y]).
    static constexpr uint32_t kMapCases = 6;
    uint16_t maps[kMapCases][8] = {};
    bool mapped[kMapCases] = {};
    uint64_t in_place_us = 0, copied_us = 0;   // a draw into a 1920 x 1080 target in the video memory, and into a 1900 x 1080 one copied (each the mean of kTimedDraws)
    uint64_t engine_us = 0, copy_in_us = 0, copy_out_us = 0;   // of the copied draws, where the time went (the rings' figures)
    uint64_t targets_in_place = 0, targets_copied = 0, textures_in_place = 0, textures_copied = 0;
  };
  static constexpr uint32_t kTimedDraws = 8;
  Gfx11InPlaceCheck check_gfx11_in_place();

 private:
  // Look for a 3D engine on the GPU and use it if it works (sets the device, or the reason there is none); and give it back (RenderNodeAccel.cpp).
  void build_accelerated(hardware::VirtioGpu* virtio, hardware::VmwareSvgaGpu* vmware, hardware::IntelGpu* intel, hardware::AmdVegaM* vega, hardware::AmdGfx11Rings* gfx11,
                         allocators::IAllocator& allocator, bool allow_acceleration, bool allow_intel_render);
  void destroy_accelerated();
  void build_venus(hardware::VirtioGpu& virtio, allocators::IAllocator& allocator);
  bool self_test(IGraphicsDevice& device);
  // Draws a triangle on the device and looks at the pixel: for back ends whose protocol could not be tried against a real host in advance.
  bool drawing_test(IGraphicsDevice& device);

  hardware::IGraphicsProcessingUnit* gpu_;
  SoftwareDevice software_;
  alignas(8) unsigned char virgl_storage_[sizeof(VirglDevice)];
  alignas(8) unsigned char svga_storage_[sizeof(SvgaDevice)];
  // The accelerated device is used through the GPU scheduler's wrapper (it is shared by the 2D renderer, the 3D test window, the browser's canvases, OpenGL and the
  // Direct3D layer, which run on different threads: one call at a time, the next caller chosen by docs/GpuScheduling.md); raw_device_ is the real one.
  alignas(8) unsigned char locked_storage_[sizeof(ScheduledDevice)];
  ScheduledDevice* locked_ = nullptr;
  IGraphicsDevice* raw_device_ = nullptr;
  bool svga_ = false;
  IntelRenderStack* intel_stack_ = nullptr;          // (RenderNodeAccel.cpp makes and destroys it, so this file needs nothing of the Intel driver)
  allocators::IAllocator* intel_allocator_ = nullptr;
  VenusDevice* venus_device_ = nullptr;              // (the host's Vulkan through virtio-gpu's Venus, when it is the node's: allocated from venus_allocator_)
  allocators::IAllocator* venus_allocator_ = nullptr;
  VegaGraphicsDevice* vega_device_ = nullptr;        // (the Vega M's device, when it is the node's: allocated from vega_allocator_)
  allocators::IAllocator* vega_allocator_ = nullptr;
  Gfx11HybridDevice* gfx11_device_ = nullptr;        // (the Strix Halo's device, when it is the node's: allocated from gfx11_allocator_)
  allocators::IAllocator* gfx11_allocator_ = nullptr;
  hardware::AmdGfx11Rings* gfx11_rings_ = nullptr;
  const char* reason_ = "";
  FixedString<96> reason_text_;
  IGraphicsDevice* gpu_device_ = nullptr;
  IGraphicsDevice* active_ = nullptr;
};

}  // namespace graphics
