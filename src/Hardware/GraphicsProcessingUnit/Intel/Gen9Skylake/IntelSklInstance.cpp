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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklShaders.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// DisplaySkylakeAndLater.md: the universal plane block of pipe p, plane 1.
constexpr uint32_t kPlaneBase = 0x70180, kPipeStride = 0x1000;
constexpr uint32_t kPlaneCtl = 0x0, kPlaneStride = 0x8, kPlaneSize = 0x10, kPlaneSurf = 0x1C;
constexpr uint32_t kPlaneEnable = 1u << 31;
constexpr uint32_t kTilingShift = 10, kTilingMask = 0x7;
constexpr uint32_t kTilingLinear = 0, kTilingX = 1;
constexpr uint32_t kPipes = 3;   // A, B, C on Gen9
constexpr uint64_t kPage = 4096;

}  // namespace

bool firmware_framebuffer(driver::IRegisterSpace& bar0, uint64_t* start, uint64_t* bytes) {
  if (!start || !bytes) [[unlikely]] return false;
  uint64_t low = ~uint64_t{0}, high = 0;
  for (uint32_t pipe = 0; pipe < kPipes; ++pipe) {
    const uint32_t block = kPlaneBase + kPipeStride * pipe;
    const uint32_t ctl = bar0.read32(block + kPlaneCtl);
    if (ctl == 0xFFFFFFFFu || (ctl & kPlaneEnable) == 0) continue;
    const uint32_t tiling = (ctl >> kTilingShift) & kTilingMask;
    // PLANE_STRIDE counts 64 bytes for a linear surface, tile widths for a tiled one (X: 512 bytes, Y: 128 bytes).
    const uint64_t unit = tiling == kTilingLinear ? 64 : tiling == kTilingX ? 512 : 128;
    const uint64_t stride = uint64_t{bar0.read32(block + kPlaneStride) & 0x7FFu} * unit;
    const uint64_t height = ((bar0.read32(block + kPlaneSize) >> 16) & 0x1FFFu) + 1;
    const uint64_t surface = bar0.read32(block + kPlaneSurf) & 0xFFFFF000u;
    if (stride == 0) continue;
    const uint64_t end = (surface + stride * height + kPage - 1) & ~(kPage - 1);
    low = surface < low ? surface : low;
    high = end > high ? end : high;
  }
  if (high == 0) return false;
  *start = low;
  *bytes = high - low;
  return true;
}

const char* gt_failure_text(SklGtStep step) {
  switch (step) {
    case SklGtStep::None: return "start failed";
    case SklGtStep::Sanitize: return "start failed: forcewake";
    case SklGtStep::Reset: return "start failed: GT reset";
    case SklGtStep::Topology: return "start failed: fuses";
    case SklGtStep::Clocks: return "start failed: timestamp clock";
    case SklGtStep::Memory: return "start failed: GGTT and stolen memory";
    case SklGtStep::Vgpu: return "start failed: GVT-g GGTT ranges";
    case SklGtStep::Buffers: return "start failed: out of memory";
    case SklGtStep::BringUp: return "start failed: GT bring-up";
    case SklGtStep::Rc6: return "start failed: RC6";
    case SklGtStep::Interrupts: return "start failed: interrupts";
    case SklGtStep::Rps: return "start failed: RPS";
    case SklGtStep::KernelContexts: return "start failed: kernel contexts";
    case SklGtStep::Running: return "running";
  }
  return "start failed";
}

// ---------------------------------------------------------------- probe

const char* IntelSklProbe::name() const { return owner_.name(); }
const char* IntelSklProbe::status() const { return owner_.status(); }
bool IntelSklProbe::start() { return owner_.gt() && owner_.gt()->running(); }
bool IntelSklProbe::resume() { return owner_.gt() && owner_.gt()->running(); }
uint64_t IntelSklProbe::vram_bytes() const {
  IntelSklGt* gt = owner_.gt();
  return gt ? gt->stolen().stolen_bytes : 0;
}

// ---------------------------------------------------------------- instance

const char* IntelSklInstance::name() const {
  if (identity_.platform == intel_mem::Platform::Count) return "Intel Gen9 graphics";
  return identity_.name[0] != '\0' ? identity_.name : "Intel Gen9 graphics";
}

bool IntelSklInstance::fail(const char* status) {
  status_ = status;
  graphics_.reset();
  shader_.reset();
  video_.reset();
  display_.reset();   // unlinked from the GT first
  gt_.reset();   // stops the GT: interrupts off and detached, engines stopped, buffers freed
  facts_.reset();
  msi_.reset();
  release_function();
  return false;
}

void IntelSklInstance::release_function() {
  if (dma_claimed_) release_device_dma(context_.pci_device.address);
  dma_claimed_ = false;
  function_.reset();   // the command word as it was
}

bool IntelSklInstance::start() {
  if (gt_) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || !services.pci || !services.allocator || !services.time) [[unlikely]] return fail("missing services");
  if (!services.registers && !services.register_spaces) [[unlikely]] return fail("missing services");
  const IPciBus& bus = *services.pci;
  const PciAddress address = context_.pci_device.address;
  IntelSklConfigSpace& config = config_.emplace(bus, address);
  // 1.1 and 1.2 from the configuration space itself.
  const uint32_t ids = config.read32(pci::kVendorDevice);
  if (ids == 0xFFFFFFFFu) [[unlikely]] return fail("the function does not answer");
  if ((ids & 0xFFFFu) != pci::kVendorIntel) [[unlikely]] return fail("not an Intel device");
  const uint8_t revision = config.read8(pci::kRevisionClass);
  if (!identify(static_cast<uint16_t>(ids >> 16), revision, &identity_)) [[unlikely]] return fail("not a Gen9 device");
  // Section 4: BAR 0 is 64-bit and 16 MiB; BAR 2 the aperture (it may be absent).
  IntelSklBar bar0, bar2;
  if (!read_memory_bar(bus, address, pci::kBarMmio, &bar0)) [[unlikely]] return fail("BAR 0 not assigned");
  if (!bar0.is64 || bar0.bytes != kBar0Bytes) [[unlikely]] return fail("BAR 0 is not a 16 MiB 64-bit BAR");
  if (!read_memory_bar(bus, address, pci::kBarAperture, &bar2)) bar2 = IntelSklBar{};
  // Step 1.
  IntelSklPciFunction& function = function_.emplace(bus, address);
  if (!function.enable()) [[unlikely]] return fail("memory decoding and bus mastering would not switch on");
  // Step 2.
  driver::IRegisterSpace* mmio = driver::driver_register_space(services, bar0.base, kBar0Bytes, mmio_storage_);
  if (!mmio) [[unlikely]] return fail("BAR 0 not mapped");
  // 15.8 rules 1 and 2: a vGPU is not real hardware; it runs in guest mode when the host emulates what the guest needs.
  vgpu_ = false;
  vgpu_info_ = IntelSklVgpuInfo{};
  const MemStatus pv = read_vgpu_info(*mmio, &vgpu_info_);
  if (pv == MemStatus::Ok) {
    const VgpuRefusal refusal = check_vgpu_caps(vgpu_info_);
    if (refusal != VgpuRefusal::None) [[unlikely]] return fail(vgpu_refusal_text(refusal));
    vgpu_ = true;
  }
  claim_device_dma(address);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;

  IntelSklGtResources resources;
  resources.identity = identity_;
  resources.bar0 = mmio;
  resources.config = &config;
  resources.time = services.time;
  resources.allocator = services.allocator;
  resources.aperture_bytes = bar2.bytes;
  uint64_t fb_start = 0, fb_bytes = 0;
  resources.vgpu = vgpu_;
  resources.vgpu_info = vgpu_info_;
  resources.firmware = services.firmware;   // 8: read only when options().uc.load is set
  if (!vgpu_ && firmware_framebuffer(*mmio, &fb_start, &fb_bytes)) {
    resources.framebuffer_start = fb_start;
    resources.framebuffer_bytes = fb_bytes;
  }
  gt_ = UniquePointer<IntelSklGt>::make(*services.allocator, resources, options_);
  if (!gt_) [[unlikely]] return fail("out of memory");
  // Step 5: one MSI vector aimed at the boot core; the GT polls when there are no message interrupts.
  IIntelSklMessageTarget* target = nullptr;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  if (services.interrupts) target = &msi_.emplace(bus, address, destination);
  const MemStatus st = gt_->start(services.interrupts, target);
  if (st != MemStatus::Ok) [[unlikely]] {
    failed_step_ = gt_->failed_step();
    failed_mem_step_ = gt_->mem_step();
    failed_status_ = st;
    return fail(gt_failure_text(failed_step_));
  }
  // Section 17.
  facts_ = UniquePointer<intel_mem::I915DeviceFacts>::make(*services.allocator);
  if (!facts_) [[unlikely]] return fail("out of memory");
  IntelSklI915Inputs inputs;
  inputs.engines = gt_->engines();
  inputs.timestamp_hz = gt_->timestamp().clock.hz();
  inputs.system_memory_bytes = system_bytes_;
  inputs.system_memory_free = system_free_;
  inputs.stolen_bytes = gt_->stolen().stolen_bytes;
  inputs.huc_status = gt_->huc_status();
  if (make_skl_i915_facts(identity_, gt_->topology(), inputs, facts_.get()) != MemStatus::Ok) [[unlikely]] {
    return fail("start failed: device facts");
  }
  if (vgpu_) apply_vgpu_facts(vgpu_info_, identity_, facts_.get());
  // Section 12: the display on the running GT. Anything short of a picture leaves the GT running without one.
  SklDisplayResources display;
  display.services = services;
  display.function = address;
  display.mmio = mmio;
  display.config = &config;
  display.gt = gt_.get();
  display.aperture_base = bar2.base;
  display_ = UniquePointer<IntelSklDisplay>::make(*services.allocator, display, display_options_);
  if (!display_) [[unlikely]] return fail("out of memory");
  display_step_ = display_->start();   // (one that did not come up holds nothing and stays for its diagnostics)
  // Section 13: the video engines on the running GT. Like the display, a video device that cannot be made (memory) or opened (no VCS0)
  // leaves the GT running without one: video_codec() is then null.
  video_ = UniquePointer<IntelSklVideoDevice>::make(*services.allocator, *services.allocator, *gt_);
  if (video_ && !video_->initialize()) [[unlikely]] video_.reset();
  // DriverArchitecture.md 4.4: the EU compiler of the ExecutionUnitIsa unit for this device.
  const Optional<intel_eu::DeviceTraits> traits = eu_device_traits(identity_);
  if (!traits.has_value()) [[unlikely]] return fail("not a Gen9 device");
  shader_.emplace(*services.allocator, traits.value());
  // Contract 4.3: the 3D device on the running GT with that compiler. One that cannot be made (memory, a context) leaves the GT running
  // without it: graphics_device() is then null.
  graphics_ = UniquePointer<IntelSklGraphicsDevice>::make(*services.allocator, *services.allocator, *gt_, *shader_);
  if (graphics_) {
    graphics_->set_display_source([](void* self) { return static_cast<IntelSklInstance*>(self)->display(); }, this);
    if (!graphics_->initialize()) [[unlikely]] graphics_.reset();
  }
  status_ = running_text();
  return true;
}

void IntelSklInstance::stop() {
  if (!gt_ && !function_.has_value()) return;
  graphics_.reset();   // (its contexts and memory back while the GT is there)
  shader_.reset();
  video_.reset();   // (shutdown: every session's memory back while the GT is there)
  display_.reset();
  gt_.reset();
  facts_.reset();
  msi_.reset();
  release_function();
  status_ = "stopped";
}

bool IntelSklInstance::suspend() {
  if (!gt_) return true;
  if (video_) video_->suspend();   // the picture in progress ends; later ones are refused until resume
  if (graphics_) graphics_->suspend();   // the same for a render pass or a present
  // The display first (its interrupts run through the GT's), then the GT.
  if (display_ && !display_->suspend()) [[unlikely]] {
    display_.reset();   // a display that cannot suspend is dropped; the GT goes on without it
    display_step_ = SklDisplayStep::Initialize;
  }
  const MemStatus st = gt_->suspend();
  status_ = st == MemStatus::Ok ? "suspended" : "suspended (the GT did not answer)";
  return true;   // the device is quiet either way: interrupts off, engines stopped, forcewake released
}

bool IntelSklInstance::resume() {
  if (!gt_) return true;
  if (gt_->resume() != MemStatus::Ok) [[unlikely]] {
    status_ = "lost on resume";
    return false;
  }
  if (facts_) facts_->huc_status = gt_->huc_status();   // the GuC (and the HuC with it) was loaded again
  if (video_) video_->resume();
  if (graphics_) graphics_->resume();
  // The display after the GT. One that does not come back is dropped: the GT keeps running.
  if (display_ && !display_->resume()) [[unlikely]] {
    display_.reset();
    display_step_ = SklDisplayStep::Initialize;
  }
  status_ = running_text();
  return true;
}

const char* IntelSklInstance::running_text() const {
  const bool delivered = gt_ && gt_->interrupts_delivered();
  if (vgpu_) return delivered ? "running (GVT-g vGPU)" : "running (GVT-g vGPU, polling: no message interrupt)";
  if (display_ && display_->running()) return delivered ? "running" : "running (polling: no message interrupt)";
  return delivered ? "running (no display)" : "running (polling: no message interrupt; no display)";
}

}  // namespace hardware::intel_skl
