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

// The Tegra unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14): the host1x node of every SoC of
// docs/Hardware/Nvidia/Tegra.md 1.1, found by its compatible string (1.2), with its apertures, syncpoint lines, clock and resets (4.1) and the
// `nvidia,channels` / `nvidia,syncpoints` ranges a hypervisor gives a guest (7.1).
//
// The engines are nodes of their own (gr2d, gr3d, VIC, NVDEC, NVJPG, NVENC, OFA: 1.2, 13), but a SoC has one host1x and every engine is its client: the
// host1x instance claims every enabled engine node of the bus when it starts (as the RKNN unit's first core claims the others), builds one
// NvTegraEngine per node and offers it to its NvTegraDrmDevice. The host offers the engine nodes to no unit of their own.
//
// The display (DCs, hub, SORs, DPAUX, HDMI: 3.4, 4.2) is built the same way, by the host1x instance once host1x runs (NvTegraDisplay: the heads' vsync
// syncpoints are host1x syncpoints, and the HW01/02 vblank reservation is given back after the DC reset), and offered as the instance's display().
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr char kInstanceName[] = "NVIDIA Tegra host1x";

constexpr StringView kCompatible[] = {"nvidia,tegra20-host1x",  "nvidia,tegra30-host1x",  "nvidia,tegra114-host1x", "nvidia,tegra124-host1x",
                                      "nvidia,tegra132-host1x", "nvidia,tegra210-host1x", "nvidia,tegra186-host1x", "nvidia,tegra194-host1x",
                                      "nvidia,tegra234-host1x", "nvidia,tegra264-host1x"};

// A property of one big-endian cell, or of two (a 64-bit value). False when absent or of another size.
bool number_property(const driver::IPlatformBus* bus, const driver::PlatformDevice& device, StringView name, uint64_t* value) {
  ConstByteView bytes;
  if (!bus || !bus->property(device, name, &bytes)) return false;
  ByteReader reader(bytes);
  if (bytes.size() == 4) *value = reader.be32();
  else if (bytes.size() == 8) *value = uint64_t{reader.be32()} << 32 | reader.be32();
  else return false;
  return reader.ok();
}

// A `<first count>` property of two big-endian cells. False when absent; `valid` false when present but malformed.
bool range_property(const driver::IPlatformBus* bus, const driver::PlatformDevice& device, StringView name, uint32_t* first, uint32_t* count, bool* valid) {
  ConstByteView bytes;
  if (!bus || !bus->property(device, name, &bytes)) return false;
  ByteReader reader(bytes);
  *first = reader.be32();
  *count = reader.be32();
  *valid = reader.ok() && reader.at_end();
  return true;
}

class NvTegraHost1xDriver final : public driver::IDriverInstance {
 public:
  explicit NvTegraHost1xDriver(const driver::DriverBindContext& context) : services_(context.services), device_(*context.platform_device) {}
  ~NvTegraHost1xDriver() { stop(); }

  const char* name() const override { return kInstanceName; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (host1x_.started()) return true;
    NvTegraHost1x::Config config;
    const char* why = describe(&config);
    if (why) [[unlikely]] {
      (void)status_.assign(why);
      return false;
    }
    const NvTegraHost1x::StartError error = host1x_.start(config);
    if (error != NvTegraHost1x::StartError::None) [[unlikely]] {
      status_.clear();
      (void)status_.append(host1x_.failed_step());
      if (error == NvTegraHost1x::StartError::NoPower) {
        (void)status_.append(": ");
        (void)status_.append(driver::resource_status_name(host1x_.resource_status()));
      }
      return false;
    }
    if (!drm_.initialize({&host1x_, services_.allocator, services_.time})) [[unlikely]] {
      host1x_.stop();
      (void)status_.assign("the DRM device could not be set up");
      return false;
    }
    claim_engines();
    NvTegraDisplay::Config display;
    display.services = services_;
    display.soc = host1x_.soc();
    display.syncpoints = &host1x_.syncpoints();
    (void)display_.start(display);   // a board without a display (or a display this unit cannot drive) runs host1x all the same; the status says why
    write_running_status("running: ");
    return true;
  }

  // Every DRM file must have been closed (the render node's business).
  void stop() override {
    if (!host1x_.started()) return;
    display_.stop();
    for (UniquePointer<EngineSlot>& slot : engines_) {
      if (slot) (void)drm_.remove_client(slot->engine.host1x_class());
    }
    drm_.shutdown();
    for (UniquePointer<EngineSlot>& slot : engines_) slot = UniquePointer<EngineSlot>();
    engine_count_ = 0;
    host1x_.stop();
    (void)status_.assign("stopped");
  }

  // 7.5, 15.1: the channels drain (host1x's suspend), then the engines that are in use are powered down.
  bool suspend() override {
    if (!host1x_.started()) return true;
    display_.suspend();
    const bool quiet = host1x_.suspend();
    if (quiet) {
      for (UniquePointer<EngineSlot>& slot : engines_) {
        if (slot) slot->engine.suspend();
      }
    }
    (void)status_.assign(quiet ? "suspended" : "running: a channel did not drain for suspend");
    return quiet;
  }
  bool resume() override {
    if (!host1x_.started()) return true;
    if (!host1x_.resume()) [[unlikely]] {
      (void)status_.assign("suspended: the power did not come back");
      return false;
    }
    bool engines_back = true;
    for (UniquePointer<EngineSlot>& slot : engines_) {
      if (slot) engines_back &= slot->engine.resume();
    }
    engines_back &= display_.resume();
    write_running_status(engines_back ? "running (resumed): " : "running (resumed, an engine or the display did not come back): ");
    return true;
  }

  IGraphicsProcessingUnit* display() override { return display_.display(); }

  NvTegraHost1x& host1x() { return host1x_; }
  NvTegraDisplay& platform_display() { return display_; }
  NvTegraDrmDevice& drm() { return drm_; }
  NvTegraEngine* engine(uint32_t host1x_class) {
    for (UniquePointer<EngineSlot>& slot : engines_) {
      if (slot && slot->engine.host1x_class() == host1x_class) return &slot->engine;
    }
    return nullptr;
  }

 private:
  void write_running_status(const char* prefix) {
    const NvTegraSocInfo* soc = host1x_.soc();
    status_.clear();
    (void)status_.append(prefix);
    (void)status_.append(soc->name);
    (void)status_.append(" host1x ");
    (void)status_.append(host1x_revision_name(soc->revision));
    (void)status_.append(", ");
    (void)status_.append_uint(host1x_.channel_count());
    (void)status_.append(" channels, ");
    (void)status_.append_uint(host1x_.syncpoints().count());
    (void)status_.append(" syncpoints, ");
    (void)status_.append(host1x_.interrupt_driven() ? "interrupts" : "polled");
    if (host1x_.power_left_to_firmware()) (void)status_.append(", power left to the firmware");
    if (engine_count_ != 0) {
      (void)status_.append(", engines:");
      for (UniquePointer<EngineSlot>& slot : engines_) {
        if (!slot) continue;
        (void)status_.append(" ");
        (void)status_.append(engine_kind_name(slot->engine.kind()));
      }
    }
    if (display_.described()) {
      (void)status_.append(display_.running() ? "; display: " : "; ");
      (void)status_.append(display_.status());
    }
  }

  struct EngineSlot {
    driver::MmioRegisterSpace storage;   // the engine's aperture when the kernel maps it
    NvTegraEngine engine;
  };

  // The engine nodes of the bus (1.2): each enabled one this SoC has becomes a client of the DRM device. A node that cannot be driven is left alone.
  void claim_engines() {
    const driver::IPlatformBus* bus = services_.platform;
    if (!bus) return;
    for (uint32_t i = 0, count = bus->device_count(); i < count && engine_count_ < NvTegraDrmDevice::kMaxClients; ++i) {
      const driver::PlatformDevice* node = bus->device(i);
      if (!node || !node->enabled) continue;
      const NvTegraEngineMatch* match = engine_for_device(*node);
      if (!match) continue;
      uint64_t host1x_class = 0;
      (void)number_property(bus, *node, "nvidia,host1x-class", &host1x_class);
      const Optional<NvTegraEngineKind> kind = engine_kind_for_class(match->kind, static_cast<uint32_t>(host1x_class));
      if (!kind.has_value() || host1x_class > 0xFFFF) [[unlikely]] continue;
      UniquePointer<EngineSlot> slot = UniquePointer<EngineSlot>::make(*services_.allocator);
      if (!slot) [[unlikely]] continue;
      NvTegraEngine::Config config;
      config.device = node;
      config.soc = host1x_.soc();
      config.kind = kind.value();
      config.resources = services_.resources;
      config.time = services_.time;
      config.allocator = services_.allocator;
      config.firmware = services_.firmware;
      if (node->range_count != 0) config.registers = driver::driver_register_space(services_, node->ranges[0].base, node->ranges[0].bytes, slot->storage);
      const driver::PlatformReference* iommu = node->reference(driver::PlatformReferenceKind::Iommu, StringView());
      config.stream_id = iommu && iommu->cell_count ? iommu->cells[0] & 0xFFFF : kStreamIdBypass;
      NvTegraBootRomOffsets& o = config.boot_rom;
      (void)number_property(bus, *node, "nvidia,bl-manifest-offset", &o.bl_manifest);
      (void)number_property(bus, *node, "nvidia,bl-code-offset", &o.bl_code);
      (void)number_property(bus, *node, "nvidia,bl-data-offset", &o.bl_data);
      (void)number_property(bus, *node, "nvidia,os-manifest-offset", &o.os_manifest);
      (void)number_property(bus, *node, "nvidia,os-code-offset", &o.os_code);
      (void)number_property(bus, *node, "nvidia,os-data-offset", &o.os_data);
      if (!slot->engine.initialize(config)) continue;          // not an engine of this SoC, or its registers are out of reach
      if (!drm_.add_client(slot->engine.client())) continue;   // a second node of a class already taken
      for (UniquePointer<EngineSlot>& free_slot : engines_) {
        if (!free_slot) {
          free_slot = static_cast<UniquePointer<EngineSlot>&&>(slot);
          break;
        }
      }
      ++engine_count_;
    }
  }

  // The configuration from the node; the reason as text when the node cannot be driven.
  const char* describe(NvTegraHost1x::Config* config) {
    const NvTegraSocInfo* soc = soc_for_host1x(device_);
    if (!soc) [[unlikely]] return "not a host1x this unit knows";
    config->device = &device_;
    config->soc = soc;
    config->resources = services_.resources;
    config->time = services_.time;
    config->interrupts = services_.interrupts;
    config->allocator = services_.allocator;
    // The apertures (4.1): one before Tegra186; "vm", "hypervisor" and, from Tegra234, "common" after.
    const driver::PlatformRange* main = nullptr;
    const driver::PlatformRange* hypervisor = nullptr;
    const driver::PlatformRange* common = nullptr;
    if (!soc->wide()) {
      main = device_.range_count ? &device_.ranges[0] : nullptr;
    } else {
      main = device_.range("vm");
      hypervisor = device_.range("hypervisor");
      common = soc->has_common() ? device_.range("common") : nullptr;
    }
    if (!main) [[unlikely]] return "no register window";
    config->main = driver::driver_register_space(services_, main->base, main->bytes, main_storage_);
    if (!config->main) [[unlikely]] return "the registers could not be mapped";
    if (hypervisor) {
      config->hypervisor = driver::driver_register_space(services_, hypervisor->base, hypervisor->bytes, hypervisor_storage_);
      if (!config->hypervisor) [[unlikely]] return "the hypervisor registers could not be mapped";
    }
    if (common) {
      config->common = driver::driver_register_space(services_, common->base, common->bytes, common_storage_);
      if (!config->common) [[unlikely]] return "the common registers could not be mapped";
    }
    // The syncpoint lines: "syncpt0".."syncpt7"; else "syncpt", else the first unnamed interrupt (4.1).
    static constexpr StringView kLineNames[kMaxSyncpointLines] = {"syncpt0", "syncpt1", "syncpt2", "syncpt3", "syncpt4", "syncpt5", "syncpt6", "syncpt7"};
    const uint32_t wanted = soc->has_common() ? kMaxSyncpointLines : 1;
    for (uint32_t i = 0; i < wanted; ++i) {
      const driver::PlatformInterrupt* line = device_.interrupt(kLineNames[i]);
      if (!line) break;
      config->lines[config->line_count++] = NvTegraHost1x::Line{line->number, line->level, line->active_high};
    }
    if (config->line_count == 0) {
      const driver::PlatformInterrupt* line = device_.interrupt("syncpt");
      for (uint32_t i = 0; !line && i < device_.interrupt_count; ++i) {
        if (device_.interrupts[i].name.empty()) line = &device_.interrupts[i];
      }
      if (line) config->lines[config->line_count++] = NvTegraHost1x::Line{line->number, line->level, line->active_high};
    }
    // A guest's share (7.1).
    bool valid = true;
    if (range_property(services_.platform, device_, "nvidia,channels", &config->first_channel, &config->channel_count, &valid) && !valid) [[unlikely]] {
      return "bad nvidia,channels";
    }
    if (range_property(services_.platform, device_, "nvidia,syncpoints", &config->first_syncpoint, &config->syncpoint_count, &valid) && !valid) [[unlikely]] {
      return "bad nvidia,syncpoints";
    }
    // host1x's own stream ID for its fetches (HW06+): the first cell of its `iommus`.
    const driver::PlatformReference* iommu = device_.reference(driver::PlatformReferenceKind::Iommu, StringView());
    config->stream_id = iommu && iommu->cell_count ? iommu->cells[0] & 0xFFFF : kStreamIdBypass;
    return nullptr;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& device_;
  driver::MmioRegisterSpace main_storage_, hypervisor_storage_, common_storage_;
  NvTegraHost1x host1x_;
  NvTegraDrmDevice drm_;
  UniquePointer<EngineSlot> engines_[NvTegraDrmDevice::kMaxClients];
  uint32_t engine_count_ = 0;
  NvTegraDisplay display_;
  FixedString<256> status_;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<NvTegraHost1xDriver>(*services.allocator, context);
}

}  // namespace

ArrayView<const StringView> host1x_compatibles() { return ArrayView<const StringView>(kCompatible); }

// (No RTTI in the kernel: the instance is recognised by its name, which no other unit uses.)
NvTegraDrmDevice* nv_tegra_drm_device(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  NvTegraHost1xDriver& driver = static_cast<NvTegraHost1xDriver&>(instance);
  return driver.host1x().started() ? &driver.drm() : nullptr;
}

NvTegraDisplay* nv_tegra_display(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  return &static_cast<NvTegraHost1xDriver&>(instance).platform_display();
}

NvTegraEngine* nv_tegra_engine(driver::IDriverInstance& instance, uint32_t host1x_class) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  return static_cast<NvTegraHost1xDriver&>(instance).engine(host1x_class);
}

void register_nv_tegra(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv-tegra-host1x";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible);
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::nv_tegra
