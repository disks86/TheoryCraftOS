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

// The virtio-gpu unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md section 3.14).
//
// Two kinds of device match: the modern PCI function 1af4:1050 (docs/Hardware/Virtual/VirtioGpu.md section 1), and a devicetree node
// "virtio,mmio". Every virtio device of a virtual machine has such a node, whatever it is; the device ID in the window's header says what it
// is, so start() reads it and refuses a node that is not a GPU (the node is then offered to the next unit), touching nothing else.
//
// What the instance offers: display() (VgpuDisplay: the framebuffer and the scanouts as connectors) when the device has scanouts; a
// render-only device (num_scanouts 0) offers none. The capsets (VgpuCapsets), the 3D contexts (VgpuContexts, with VIRGL) and the blobs
// (VgpuBlobs, with RESOURCE_BLOB) are kept for the 3D layers above, and with them the DRM uAPI's device side (VgpuVirtGpuHost, offered as
// VgpuParts::virtgpu_host). graphics_device() (x86-64 only, where the Graphics3D layer is built)
// is the virgl device (VgpuGraphicsDevice), made on the first call when VIRGL was negotiated; nothing consumes it yet (DriverArchitecture.md
// 4.3: RenderNode does not look at GpuNode::unit), see the status file's integration request.
//
// Suspend resets the device whatever the kind of sleep (IDriverInstance::suspend() does not say S3 or S4), so it is refused while a 3D
// context or a host blob exists (section 15: they cannot be re-created by the guest); GUEST blobs are re-created on resume.
//
// Order of the parts: the display is shut down (UNREF answered) before the device is reset, and destroyed after it, so that memory the
// device held is freed only once it cannot read it any more. Suspend turns the display off before the device and puts it back when the
// device refuses to suspend; resume starts the device and then re-creates the display's resources.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransport.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtGpuHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuRegistration.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"

namespace hardware::virtio_gpu {

namespace {

constexpr driver::PciMatch kPci[] = {{0x1AF4, 0x1050, 0xFFFF, 0xFF, 0xFF}};
constexpr StringView kCompatible[] = {"virtio,mmio"};
// The virtio-mmio window holds the registers up to the configuration space at 0x100, then the 20 bytes of virtio_gpu_config.
constexpr uint64_t kMmioMinimum = 0x100 + 20;

class VgpuInstance final : public driver::IDriverInstance {
 public:
  explicit VgpuInstance(const driver::DriverBindContext& context) : context_(context) {}
  ~VgpuInstance() { stop(); }

  const char* name() const override { return "virtio-gpu"; }
  const char* status() const override { return status_; }

  bool start() override {
    const driver::DriverServices& services = context_.services;
    VgpuTransport* transport = nullptr;
    VgpuDevice::Settings config;
    config.allocator = services.allocator;
    config.time = services.time;
    config.interrupts = services.interrupts;
    if (context_.is_pci()) {
      pci_.emplace(services, context_.pci_device);
      const VgpuPciTransport::Open opened = pci_.value().open();
      if (opened != VgpuPciTransport::Open::Ok) [[unlikely]] {
        status_ = open_text(opened);
        pci_.reset();
        return false;
      }
      transport = &pci_.value();
      // MSI-X (section 4): the function's table through PciMsix, messages to the boot core. Without the bus, the mapper or interrupt
      // lines the ISR byte is polled. INTx is not used: no host numbers a PCI function's INTx pin as a line (DriverArchitecture.md 3.11).
      if (services.pci && services.registers && services.interrupts) {
#if defined(__x86_64__)
        const uint64_t destination = kernel::core_hardware_id(0);
#else
        const uint64_t destination = ~uint64_t{0};
#endif
        messages_.emplace(*services.pci, *services.registers, context_.pci_device.address, destination);
        config.messages = &messages_.value();
      }
    } else {
      const driver::PlatformDevice& device = *context_.platform_device;
      if (device.range_count == 0 || device.ranges[0].bytes < kMmioMinimum) [[unlikely]] {
        status_ = "virtio-mmio: no register window";
        return false;
      }
      driver::IRegisterSpace* window = driver::driver_register_space(services, device.ranges[0].base, device.ranges[0].bytes, window_storage_);
      if (!window) [[unlikely]] {
        status_ = "virtio-mmio: window not mapped";
        return false;
      }
      mmio_.emplace(*window);
      const VgpuMmioTransport::Probe probed = mmio_.value().probe();
      if (probed != VgpuMmioTransport::Probe::Ok) {
        status_ = probe_text(probed);
        mmio_.reset();
        return false;
      }
      transport = &mmio_.value();
      if (device.interrupt_count > 0) {
        config.has_line = true;
        config.line = device.interrupts[0].number;
        config.level = device.interrupts[0].level;
        config.active_high = device.interrupts[0].active_high;
      }
    }
    device_.emplace(*transport, config);
    VgpuDevice& device = device_.value();
    if (!device.start()) [[unlikely]] {
      status_ = VgpuDevice::step_name(device.failed_step());
      device_.reset();
      messages_.reset();
      mmio_.reset();
      pci_.reset();
      return false;
    }
    capsets_.emplace(device, *services.allocator);
    if (device.has(feature::kVirgl) || device.has(feature::kResourceBlob)) {
      render_.emplace(device.control(), *services.allocator, &device.resource_ids());
      contexts_.emplace(device, *services.allocator);
      blobs_.emplace(device, render_.value(), contexts_.value(), *services.allocator);
      (void)blobs_.value().initialize();   // false: a window whose alignment cannot be managed; blobs work without MAP_BLOB
      host_.emplace(device, capsets_.value(), &contexts_.value(), &blobs_.value(), *services.allocator);
    }
    if (device.scanout_count() > 0) {
      display_.emplace(device, *services.allocator);
      if (!display_.value().initialize()) [[unlikely]] {
        // The device runs but no picture could be set up (memory, or the device refused every mode): nothing is offered upward.
        display_.value().shutdown();
        device.stop();
        display_.value().device_reset();
        display_.reset();
        drop_render();
        capsets_.reset();
        device_.reset();
        messages_.reset();
        mmio_.reset();
        pci_.reset();
        status_ = "no display mode could be set";
        return false;
      }
    }
    status_ = "running";
    return true;
  }

  void stop() override {
    // The reset below takes every host object (contexts, blobs, mappings): their records are dropped without commands. The memory a
    // GUEST blob names is its owner's, who frees it only after stop() returned.
    if (blobs_.has_value()) blobs_.value().device_reset(false);
    if (contexts_.has_value()) contexts_.value().device_reset();
    if (display_.has_value()) display_.value().shutdown();   // while the device still answers
    if (device_.has_value()) device_.value().stop();          // reset: the device lets go of every buffer
#if defined(__x86_64__)
    if (graphics_.has_value()) {
      graphics_.value().device_reset();   // (after the reset: the memory the device read is freed now)
      graphics_.reset();
    }
    graphics_failed_ = false;
#endif
    if (display_.has_value()) {
      display_.value().device_reset();
      display_.reset();
    }
    drop_render();
    if (capsets_.has_value()) {
      capsets_.value().device_reset(true);
      capsets_.reset();
    }
    device_.reset();
    messages_.reset();
    mmio_.reset();
    pci_.reset();
    status_ = "stopped";
  }

  bool suspend() override {
    if (!device_.has_value()) [[unlikely]] return false;
    if ((contexts_.has_value() && contexts_.value().count() > 0) || (blobs_.has_value() && blobs_.value().host_blob_count() > 0)) [[unlikely]] {
      status_ = "suspend refused: 3D contexts or host blobs cannot be re-created";
      return false;
    }
    if (display_.has_value()) display_.value().suspend_display();
    if (!device_.value().suspend()) [[unlikely]] {
      if (display_.has_value()) display_.value().restore_display();   // section 15: a queue did not drain, the display comes back
      return false;
    }
    if (display_.has_value()) display_.value().device_reset();
    if (capsets_.has_value()) capsets_.value().device_reset(false);
    if (blobs_.has_value()) blobs_.value().device_reset(true);   // GUEST blobs kept for resume
    if (contexts_.has_value()) contexts_.value().device_reset();
    if (render_.has_value()) render_.value().device_reset();
    if (host_.has_value()) host_.value().device_reset(true);   // (GUEST blobs come back with their IDs)
    status_ = "suspended";
    return true;
  }

  bool resume() override {
    if (!device_.has_value()) [[unlikely]] return false;
    if (!device_.value().resume()) [[unlikely]] {
      status_ = VgpuDevice::step_name(device_.value().failed_step());
      return false;
    }
    // The resumed device may report other capsets (another host after a migration): ask again when asked.
    if (capsets_.has_value()) capsets_.value().device_reset(true);
    if (blobs_.has_value()) {
      (void)blobs_.value().initialize();
      if (blobs_.value().restore() != VgpuStatus::Ok) [[unlikely]] {
        status_ = "blobs not restored after resume";
        return false;
      }
    }
    if (display_.has_value() && !display_.value().resume_display()) [[unlikely]] {
      status_ = "display not restored after resume";
      return false;
    }
    status_ = "running";
    return true;
  }

  IGraphicsProcessingUnit* display() override { return display_.has_value() ? &display_.value() : nullptr; }
#if defined(__x86_64__)
  // The virgl 3D device, made on the first call (a context on the host from then on, so suspend is refused: section 15). Null without
  // VIRGL, or when the caps, the context or the sub-context could not be made (not tried again until the next start).
  graphics::IGraphicsDevice* graphics_device() override {
    if (graphics_.has_value()) return &graphics_.value();
    if (graphics_failed_ || !device_.has_value() || !capsets_.has_value() || !contexts_.has_value() || !render_.has_value() ||
        !device_.value().has(feature::kVirgl)) [[unlikely]]
      return nullptr;
    graphics_.emplace(device_.value(), contexts_.value(), render_.value(), capsets_.value(), vgpu_display(), *context_.services.allocator);
    if (graphics_.value().initialize() != VgpuGraphicsDevice::Init::Ok) [[unlikely]] {
      graphics_.reset();
      graphics_failed_ = true;
      return nullptr;
    }
    return &graphics_.value();
  }
#endif

  VgpuDevice* device() { return device_.has_value() ? &device_.value() : nullptr; }
  VgpuDisplay* vgpu_display() { return display_.has_value() ? &display_.value() : nullptr; }
  VgpuCapsets* capsets() { return capsets_.has_value() ? &capsets_.value() : nullptr; }
  VgpuContexts* contexts() { return contexts_.has_value() ? &contexts_.value() : nullptr; }
  VgpuBlobs* blobs() { return blobs_.has_value() ? &blobs_.value() : nullptr; }
  IRegisterMapper* mapper() { return context_.services.registers; }
  VgpuResources* render_resources() { return render_.has_value() ? &render_.value() : nullptr; }
  VgpuVirtGpuHost* virtgpu_host() { return host_.has_value() ? &host_.value() : nullptr; }

 private:
  // The 3D parts after the device was reset (or never answered again).
  void drop_render() {
    if (host_.has_value()) {   // (after the reset: its submission buffers are freed now)
      host_.value().device_reset(false);
      host_.reset();
    }
    blobs_.reset();
    contexts_.reset();
    if (render_.has_value()) render_.value().device_reset();
    render_.reset();
  }
  static const char* open_text(VgpuPciTransport::Open opened) {
    switch (opened) {
      case VgpuPciTransport::Open::Ok: return "running";
      case VgpuPciTransport::Open::NoCapabilities: return "pci: no capability list";
      case VgpuPciTransport::Open::MissingCommon: return "pci: no common configuration capability";
      case VgpuPciTransport::Open::MissingNotify: return "pci: no notification capability";
      case VgpuPciTransport::Open::MissingIsr: return "pci: no ISR capability";
      case VgpuPciTransport::Open::MissingDevice: return "pci: no device configuration capability";
      case VgpuPciTransport::Open::BadCapability: return "pci: malformed virtio capability";
      case VgpuPciTransport::Open::OutsideBar: return "pci: virtio structure outside its BAR";
      case VgpuPciTransport::Open::NotMapped: return "pci: virtio structures not mapped";
    }
    return "pci: ?";
  }
  static const char* probe_text(VgpuMmioTransport::Probe probed) {
    switch (probed) {
      case VgpuMmioTransport::Probe::Ok: return "running";
      case VgpuMmioTransport::Probe::BadMagic: return "virtio-mmio: bad magic value";
      case VgpuMmioTransport::Probe::LegacyVersion: return "virtio-mmio: legacy (version 1) device";
      case VgpuMmioTransport::Probe::BadVersion: return "virtio-mmio: unknown version";
      case VgpuMmioTransport::Probe::NotGpu: return "virtio-mmio: not a GPU";
      case VgpuMmioTransport::Probe::Dead: return "virtio-mmio: device does not answer";
      case VgpuMmioTransport::Probe::TooSmall: return "virtio-mmio: window too small";
    }
    return "virtio-mmio: ?";
  }

  driver::DriverBindContext context_;
  driver::MmioRegisterSpace window_storage_;
  Optional<VgpuMmioTransport> mmio_;
  Optional<VgpuPciTransport> pci_;
  Optional<VgpuPciMessages> messages_;
  Optional<VgpuDevice> device_;
  Optional<VgpuCapsets> capsets_;
  Optional<VgpuResources> render_;
  Optional<VgpuContexts> contexts_;
  Optional<VgpuBlobs> blobs_;
  Optional<VgpuVirtGpuHost> host_;   // (destroyed before the blobs and contexts it uses)
  Optional<VgpuDisplay> display_;
#if defined(__x86_64__)
  Optional<VgpuGraphicsDevice> graphics_;   // (destroyed before the contexts and resources it uses)
  bool graphics_failed_ = false;
#endif
  const char* status_ = "not started";
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || (!services.registers && !services.register_spaces)) [[unlikely]] return nullptr;
  if (context.is_pci() && !services.pci) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<VgpuInstance>(*services.allocator, context);
}

}  // namespace

bool vgpu_parts(driver::IDriverInstance& instance, VgpuParts* out) {
  static constexpr char kName[] = "virtio-gpu";
  const char* name = instance.name();
  if (!name) return false;
  for (uint32_t i = 0; i < sizeof(kName); ++i)   // the terminating 0 included; stops at the first difference
    if (name[i] != kName[i]) return false;
  // Safe: only VgpuInstance answers this name (the registry holds no other unit's instance under it).
  VgpuInstance& vgpu = static_cast<VgpuInstance&>(instance);
  if (!vgpu.device()) return false;
  out->device = vgpu.device();
  out->display = vgpu.vgpu_display();
  out->capsets = vgpu.capsets();
  out->render = vgpu.render_resources();
  out->contexts = vgpu.contexts();
  out->blobs = vgpu.blobs();
  out->mapper = vgpu.mapper();
  out->virtgpu_host = vgpu.virtgpu_host();
  return true;
}

void register_virtio_gpu(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "virtio-gpu";
  description.kind = driver::DriverKind::Gpu;
  description.pci = kPci;
  description.compatible = kCompatible;
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::virtio_gpu
