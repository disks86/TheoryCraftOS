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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDceDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVic.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr char kInstanceName[] = "NVIDIA Tegra host1x";

// R5: the IOMMU layer's service (a plain pointer: no constructor runs for it).
INvTegraIommu* g_iommu = nullptr;
// R14, R15, R16: the SoC services of the integrated GPU (plain pointers, set at boot).
INvTegraSocFuses* g_gpu_fuses = nullptr;
INvTegraPmc* g_gpu_pmc = nullptr;
INvTegraCpuMapper* g_gpu_cpu_mapper = nullptr;
// R18: the BPMP's message requests (refresh-limit mode of the Tegra234/264 display).
INvTegraBpmp* g_bpmp = nullptr;

constexpr char kGpuInstanceName[] = "NVIDIA Tegra GPU";
constexpr StringView kGpuCompatible[] = {"nvidia,gk20a", "nvidia,gm20b", "nvidia,gp10b"};

constexpr char kDceDisplayInstanceName[] = "NVIDIA Tegra display (DCE)";
constexpr StringView kDceDisplayCompatible[] = {"nvidia,tegra234-display", "nvidia,tegra264-display"};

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
    set_up_iommu();
    NvTegraDrmDevice::Config drm;
    drm.host1x = &host1x_;
    drm.allocator = services_.allocator;
    drm.time = services_.time;
    drm.shared = shared_.ready() ? &shared_ : nullptr;
    drm.contexts = contexts_.count() != 0 ? &contexts_ : nullptr;
    if (!drm_.initialize(drm)) [[unlikely]] {
      tear_down_iommu();
      host1x_.stop();
      (void)status_.assign("the DRM device could not be set up");
      return false;
    }
    claim_engines();
    start_video();
    start_vic();
    start_jpeg();
    start_nvenc();
    NvTegraDisplay::Config display;
    display.services = services_;
    display.soc = host1x_.soc();
    display.syncpoints = &host1x_.syncpoints();
    display.shared = shared_.ready() ? &shared_ : nullptr;
    (void)display_.start(display);   // a board without a display (or a display this unit cannot drive) runs host1x all the same; the status says why
    write_running_status("running: ");
    return true;
  }

  // Every DRM file must have been closed (the render node's business).
  void stop() override {
    if (!host1x_.started()) return;
    video_.shutdown();   // (every decoding session gives its channel, syncpoint, buffers and engine power back first)
    vic_.shutdown();     // (and every composition session)
    jpeg_.shutdown();    // (and every JPEG decoding session)
    video_.set_encoder(nullptr);
    nvenc_.shutdown();   // (and every encoding session)
    display_.stop();
    for (UniquePointer<EngineSlot>& slot : engines_) {
      if (slot) (void)drm_.remove_client(slot->engine.host1x_class());
    }
    drm_.shutdown();
    for (UniquePointer<EngineSlot>& slot : engines_) slot = UniquePointer<EngineSlot>();
    engine_count_ = 0;
    tear_down_iommu();   // (the engines, the display and every DRM file are gone: nothing is mapped any more)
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
  // The NVDEC device (which hands encoding to the NVENC device), else the NVENC device alone.
  IVideoCodecDevice* video_codec() override { return video_.running() ? static_cast<IVideoCodecDevice*>(&video_) : nvenc_.running() ? &nvenc_ : nullptr; }
  NvTegraVideoDevice& video() { return video_; }
  NvTegraVic& vic() { return vic_; }
  NvTegraJpegDevice& jpeg() { return jpeg_; }
  NvTegraNvencDevice& nvenc() { return nvenc_; }

  NvTegraHost1x& host1x() { return host1x_; }
  NvTegraDisplay& platform_display() { return display_; }
  NvTegraDrmDevice& drm() { return drm_; }
  NvTegraIovaSpace* shared_domain() { return shared_.ready() ? &shared_ : nullptr; }
  NvTegraMemoryContexts* memory_contexts() { return contexts_.count() != 0 ? &contexts_ : nullptr; }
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
    if (shared_.ready()) {
      (void)status_.append(", IOMMU");
      if (contexts_.count() != 0) {
        (void)status_.append(" with ");
        (void)status_.append_uint(contexts_.count());
        (void)status_.append(" memory contexts");
      }
    } else if (iommu_note_) {
      (void)status_.append(", ");
      (void)status_.append(iommu_note_);
    }
    if (engine_count_ != 0) {
      (void)status_.append(", engines:");
      for (UniquePointer<EngineSlot>& slot : engines_) {
        if (!slot) continue;
        (void)status_.append(" ");
        (void)status_.append(engine_kind_name(slot->engine.kind()));
      }
    }
    if (video_.running()) {
      (void)status_.append("; video: ");
      (void)status_.append(video_.engine_summary());
    }
    if (vic_.running()) {
      (void)status_.append("; VIC ");
      (void)status_.append(vic_version_name(vic_.version()));
      (void)status_.append(" composition");
    }
    if (jpeg_.running()) {
      (void)status_.append("; ");
      (void)status_.append(jpeg_.engine_summary());
    }
    if (nvenc_.running()) {
      (void)status_.append("; ");
      (void)status_.append(nvenc_.engine_summary());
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
      config.shared = shared_.ready() ? &shared_ : nullptr;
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

  // The VIC engine as the instance's compositor (Tegra.VideoEngines.md 2.3). Without one there is none.
  void start_vic() {
    NvTegraEngine* vic = engine(host1x_class::kVic);
    if (vic == nullptr || services_.allocator == nullptr) return;
    NvTegraNvdecLink::Config config;
    config.host1x = &host1x_;
    config.client = vic->client();
    config.shared = config.client.shared_domain && shared_.ready() ? &shared_ : nullptr;
    if (config.client.shared_domain && config.shared == nullptr) config.client.shared_domain = false;
    config.allocator = services_.allocator;
    (void)vic_.start(config);   // (out of memory: no compositor; host1x and the DRM run all the same)
  }

  // The NVJPG engine as the instance's JPEG decoding device (Tegra.VideoEngines.md 2.5, the E7D0 class, 6). Without one there is none.
  void start_jpeg() {
    NvTegraEngine* nvjpg = engine(host1x_class::kNvJpg);
    if (nvjpg == nullptr || services_.allocator == nullptr) return;
    NvTegraNvdecLink::Config config;
    config.host1x = &host1x_;
    config.client = nvjpg->client();
    config.shared = config.client.shared_domain && shared_.ready() ? &shared_ : nullptr;
    if (config.client.shared_domain && config.shared == nullptr) config.client.shared_domain = false;
    config.allocator = services_.allocator;
    (void)jpeg_.start(config);   // (out of memory: no JPEG device; host1x and the DRM run all the same)
  }

  // The first NVENC engine as the instance's H.264 encoding device (Tegra.VideoEngines.md 2.5, the C5B7 class, Tegra.Nvenc.md), handed to the NVDEC
  // device's create_encoder(). Without one there is none.
  void start_nvenc() {
    NvTegraEngine* nvenc = engine(host1x_class::kNvEnc);
    if (nvenc == nullptr) nvenc = engine(host1x_class::kNvEnc1);
    if (nvenc == nullptr || services_.allocator == nullptr) return;
    NvTegraNvdecLink::Config config;
    config.host1x = &host1x_;
    config.client = nvenc->client();
    config.shared = config.client.shared_domain && shared_.ready() ? &shared_ : nullptr;
    if (config.client.shared_domain && config.shared == nullptr) config.client.shared_domain = false;
    config.allocator = services_.allocator;
    if (!nvenc_.start(config)) return;   // (out of memory: no encoding device; host1x and the DRM run all the same)
    video_.set_encoder(&nvenc_);
  }

  // The first NVDEC engine as the instance's video codec device (Tegra.VideoEngines.md 2.4). Without one there is none.
  void start_video() {
    NvTegraEngine* nvdec = engine(host1x_class::kNvDec);
    if (nvdec == nullptr || services_.allocator == nullptr) return;
    NvTegraNvdecLink::Config video;
    video.host1x = &host1x_;
    video.client = nvdec->client();
    video.shared = video.client.shared_domain && shared_.ready() ? &shared_ : nullptr;
    if (video.client.shared_domain && video.shared == nullptr) video.client.shared_domain = false;
    video.allocator = services_.allocator;
    (void)video_.start(video);   // (out of memory: no video device; host1x and the DRM run all the same)
  }

  // 9.1: with the platform's IOMMU service, one shared domain for the clients (on the IOMMU host1x's own `iommus` names, else the first client node's)
  // and, on Tegra186+, the context devices of host1x's `iommu-map`. Without it, or when it fails, everything runs on bus addresses; the status says why.
  void set_up_iommu() {
    iommu_note_ = nullptr;
    INvTegraIommu* iommu = nv_tegra_iommu();
    const NvTegraSocInfo* soc = host1x_.soc();
    if (!iommu || soc->soc == NvTegraSoc::Tegra20) return;   // (Tegra20's GART is not used, 9.1)
    const uint32_t provider = shared_provider();
    if (provider == 0) {
      iommu_note_ = "no client behind an IOMMU";
      return;
    }
    const NvTegraIovaSpace::Error error = shared_.initialize(*iommu, provider, soc->dma_bits);
    if (error != NvTegraIovaSpace::Error::None) [[unlikely]] {
      iommu_note_ = error == NvTegraIovaSpace::Error::NoDomain ? "no IOMMU domain" : "IOMMU aperture too small";
      return;
    }
    ConstByteView map;
    if (!soc->wide() || !services_.platform || !services_.platform->property(device_, "iommu-map", &map)) return;
    NvTegraContextDevice devices[kMaxContextDevices];
    uint32_t count = 0;
    if (!parse_iommu_map(map, ArrayView<NvTegraContextDevice>(devices, kMaxContextDevices), &count) ||
        !contexts_.initialize(*iommu, *services_.allocator, ArrayView<const NvTegraContextDevice>(devices, count), soc->dma_bits)) [[unlikely]] {
      iommu_note_ = "bad iommu-map: no memory contexts";
    }
  }

  void tear_down_iommu() {
    contexts_.shutdown();
    shared_.shutdown();
  }

  // The IOMMU of the shared domain: host1x's own `iommus`, else that of the first enabled engine or display node that has one. 0: none.
  uint32_t shared_provider() const {
    const driver::PlatformReference* own = device_.reference(driver::PlatformReferenceKind::Iommu, StringView());
    if (own && own->provider != 0) return own->provider;
    const driver::IPlatformBus* bus = services_.platform;
    if (!bus) return 0;
    for (uint32_t i = 0, count = bus->device_count(); i < count; ++i) {
      const driver::PlatformDevice* node = bus->device(i);
      if (!node || !node->enabled || node == &device_) continue;
      const driver::PlatformReference* iommu = node->reference(driver::PlatformReferenceKind::Iommu, StringView());
      if (iommu && iommu->provider != 0 && (engine_for_device(*node) || is_display_head_node(*node))) return iommu->provider;
    }
    return 0;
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
  NvTegraIovaSpace shared_;          // (before the DRM device, the engines and the display: it outlives what is mapped in it)
  NvTegraMemoryContexts contexts_;
  const char* iommu_note_ = nullptr;
  NvTegraDrmDevice drm_;
  UniquePointer<EngineSlot> engines_[NvTegraDrmDevice::kMaxClients];
  uint32_t engine_count_ = 0;
  NvTegraDisplay display_;
  NvTegraVideoDevice video_;         // (after the engines and the shared domain: it is shut down before them)
  NvTegraVic vic_;                   // (likewise)
  NvTegraJpegDevice jpeg_;           // (likewise)
  NvTegraNvencDevice nvenc_;         // (likewise; video_ holds a pointer to it, which stop() clears first)
  FixedString<256> status_;
};

// The integrated GPU's paging domain (7.7 step 4) over the IOMMU service of R5: a domain of the IOMMU the node's `iommus` names, with the GPU attached.
class NvTegraGpuIommuDomain final : public INvTegraGpuIommu {
 public:
  // False (nothing held): no service, no `iommus`, no domain, an aperture that does not start at 0 or is shorter than 1 << dma_bits, or a refused attach.
  [[nodiscard]] bool open(INvTegraIommu* service, const driver::PlatformDevice& device, uint8_t dma_bits) {
    const driver::PlatformReference* reference = device.reference(driver::PlatformReferenceKind::Iommu, StringView());
    if (!service || !reference || reference->provider == 0) return false;
    INvTegraIommuDomain* domain = service->create_domain(reference->provider);
    if (!domain) [[unlikely]] return false;
    const uint64_t needed = (uint64_t{1} << dma_bits) - 1;
    if (domain->aperture_start() != 0 || domain->aperture_last() < needed || !domain->attach(*reference)) [[unlikely]] {
      service->destroy_domain(domain);
      return false;
    }
    service_ = service;
    domain_ = domain;
    reference_ = reference;
    return true;
  }
  void close() {
    if (!domain_) return;
    domain_->detach(*reference_);
    service_->destroy_domain(domain_);
    domain_ = nullptr;
    service_ = nullptr;
    reference_ = nullptr;
  }
  bool is_open() const { return domain_ != nullptr; }

  uint32_t page_bytes() const override { return domain_->page_bytes(); }
  bool map(uint64_t iova, uint64_t physical, uint64_t bytes) override { return domain_->map(iova, physical, bytes, kIommuReadWrite); }
  void unmap(uint64_t iova, uint64_t bytes) override { domain_->unmap(iova, bytes); }

 private:
  INvTegraIommu* service_ = nullptr;
  INvTegraIommuDomain* domain_ = nullptr;
  const driver::PlatformReference* reference_ = nullptr;
};

// The Tegra K1/X1/X2 GPU (`nvidia,gk20a`, `nvidia,gm20b`, `nvidia,gp10b`): one NvTegraGpuDevice on the node's BAR0, offering its shader compiler.
class NvTegraGpuDriver final : public driver::IDriverInstance {
 public:
  explicit NvTegraGpuDriver(const driver::DriverBindContext& context)
      : services_(context.services), node_(*context.platform_device), device_(*context.services.allocator) {}
  ~NvTegraGpuDriver() { stop(); }

  const char* name() const override { return kGpuInstanceName; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (device_.started()) return true;
    const NvTegraGpuChipInfo* chip = gpu_chip_by_compatible(node_);
    if (!chip || !chip->section_7_7) [[unlikely]] return refuse("not a GPU this unit drives");
    // MEM resource 0 is BAR0 (4.4).
    const driver::PlatformRange* bar0 = node_.range_count != 0 ? &node_.ranges[0] : nullptr;
    if (!bar0) [[unlikely]] return refuse("no register window");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, bar0->base, bar0->bytes, bar0_storage_);
    if (!registers) [[unlikely]] return refuse("the registers could not be mapped");
    if (!services_.resources) [[unlikely]] return refuse("no resource control: the GPU cannot be powered");
    if (!services_.firmware) [[unlikely]] return refuse("no firmware source (R9): the gr netlist cannot be read");
    NvTegraGpuDevice::Config config;
    config.device = &node_;
    config.bar0 = registers;
    config.resources = services_.resources;
    config.time = services_.time;
    config.interrupts = services_.interrupts;
    config.firmware = services_.firmware;
    config.fuses = __atomic_load_n(&g_gpu_fuses, __ATOMIC_ACQUIRE);
    config.pmc = __atomic_load_n(&g_gpu_pmc, __ATOMIC_ACQUIRE);
    if (iommu_.open(nv_tegra_iommu(), node_, chip->dma_bits)) {
      config.iommu = &iommu_;
      config.cpu = __atomic_load_n(&g_gpu_cpu_mapper, __ATOMIC_ACQUIRE);
    }
    const driver::PlatformReference* stream = node_.reference(driver::PlatformReferenceKind::Iommu, StringView());
    config.stream_id = stream && stream->cell_count ? stream->cells[0] & 0xFF : kGpuStreamIdNone;
    if (device_.start(config) != 0) [[unlikely]] {
      iommu_.close();
      (void)status_.assign(device_.status());
      return false;
    }
    (void)status_.assign(device_.status());
    return true;
  }

  void stop() override {
    if (!device_.started()) return;
    device_.stop();
    iommu_.close();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!device_.started()) return true;
    const bool ok = device_.suspend() == 0;
    (void)status_.assign(device_.status());
    return ok;
  }
  bool resume() override {
    if (!device_.started()) return true;
    const bool ok = device_.resume() == 0;
    (void)status_.assign(device_.status());
    return ok;
  }

  gpu::IShaderBackend* shader_backend() override { return device_.shader_backend(); }

  NvTegraGpuDevice& device() { return device_; }

 private:
  bool refuse(const char* why) {
    (void)status_.assign(why);
    return false;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace bar0_storage_;
  NvTegraGpuIommuDomain iommu_;   // (before the device: it outlives what is mapped in it)
  NvTegraGpuDevice device_;
  FixedString<192> status_;
};

// Whether a device-tree string list property (NUL-separated) holds `wanted`.
bool string_list_has(const driver::IPlatformBus* bus, const driver::PlatformDevice& device, StringView name, StringView wanted) {
  ConstByteView bytes;
  if (!bus || !bus->property(device, name, &bytes)) return false;
  uint64_t start = 0;
  for (uint64_t i = 0; i < bytes.size(); ++i) {
    if (bytes[i] != 0) continue;
    if (StringView(reinterpret_cast<const char*>(bytes.data() + start), i - start).equals(wanted)) return true;   // (a view of the property's bytes)
    start = i + 1;
  }
  return false;
}

// The Tegra234/264 display (`nvidia,tegra234-display`, `nvidia,tegra264-display`; Tegra.Display234.md): the display node with its DCE node
// (`nvidia,tegra234-dce`, `nvidia,tegra264-dce`), found on the bus. Offers no frame buffer of its own (the DCE's RM drives the display); its
// NvTegraDceDisplay is reached with nv_tegra_dce_display(instance).
class NvTegraDceDisplayDriver final : public driver::IDriverInstance {
 public:
  explicit NvTegraDceDisplayDriver(const driver::DriverBindContext& context) : services_(context.services), node_(*context.platform_device) {}
  ~NvTegraDceDisplayDriver() { stop(); }

  const char* name() const override { return kDceDisplayInstanceName; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (display_.running()) return true;
    NvTegraDceDisplay::Config config;
    const char* why = describe(&config);
    if (why) [[unlikely]] return refuse(why);
    const NvTegraDceDisplay::Error error = display_.start(config);
    (void)status_.assign(display_.status());
    if (error != NvTegraDceDisplay::Error::None) [[unlikely]] {
      iommu_.close();
      return false;
    }
    return true;
  }

  void stop() override {
    if (!display_.running()) return;
    display_.stop();
    iommu_.close();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!display_.running()) return true;
    const bool ok = display_.suspend(false) == NvTegraDceDisplay::Error::None;
    (void)status_.assign(display_.status());
    return ok;
  }
  bool resume() override {
    if (!display_.running()) return true;
    const bool ok = display_.resume() == NvTegraDceDisplay::Error::None;
    (void)status_.assign(display_.status());
    return ok;
  }

  NvTegraDceDisplay& dce_display() { return display_; }

 private:
  bool refuse(const char* why) {
    (void)status_.assign(why);
    return false;
  }

  // The configuration from the display node and its DCE node (Tegra.Display234.md 3, 9); the reason as text when they cannot be driven.
  const char* describe(NvTegraDceDisplay::Config* config) {
    const driver::IPlatformBus* bus = services_.platform;
    const bool t264 = node_.is_compatible("nvidia,tegra264-display");
    if (!services_.resources) [[unlikely]] return "no resource control: the display partition cannot be powered";
    uint64_t chip_id = 0;
    if (!number_property(bus, node_, "nvidia,disp-sw-soc-chip-id", &chip_id) || chip_id > 0xFFFFFFFF) [[unlikely]] return "no nvidia,disp-sw-soc-chip-id";
    config->chip_id = static_cast<uint32_t>(chip_id);
    config->display = &node_;
    config->resources = services_.resources;
    config->time = services_.time;
    config->interrupts = services_.interrupts;
    const driver::PlatformRange* nvdisplay = node_.range("nvdisplay");
    if (!nvdisplay) [[unlikely]] return "no nvdisplay register window";
    config->nvdisplay = driver::driver_register_space(services_, nvdisplay->base, nvdisplay->bytes, nvdisplay_storage_);
    if (!config->nvdisplay) [[unlikely]] return "the nvdisplay registers could not be mapped";
    if (const driver::PlatformInterrupt* line = node_.interrupt("nvdisplay")) {
      config->has_nvdisplay_line = true;
      config->nvdisplay_line = line->number;
      config->line_level = line->level;
      config->line_active_high = line->active_high;
    }
    // 6.2 step 1: the clock limits; 8.4: the boot bandwidth.
    ConstByteView cells;
    if (bus && bus->property(node_, "nvidia,max-disp-clk-rate-khz", &cells)) {
      ByteReader reader(cells);
      config->limits.disppll_khz = reader.be32();
      config->limits.sppll0_clkouta_khz = reader.be32();
      if (!reader.ok()) [[unlikely]] return "bad nvidia,max-disp-clk-rate-khz";
    }
    uint64_t value = 0;
    if (number_property(bus, node_, "nvidia,max-hub-clk-rate-khz", &value)) config->limits.hub_sppll0_clkoutb_khz = static_cast<uint32_t>(value);
    if (number_property(bus, node_, "nvidia,iso-bandwidth-kbps", &value)) config->boot_bandwidth.iso_kbps = static_cast<uint32_t>(value);
    if (number_property(bus, node_, "nvidia,dram-floor-kbps", &value)) config->boot_bandwidth.floor_kbps = static_cast<uint32_t>(value);
    config->has_bandwidth_path = node_.reference(driver::PlatformReferenceKind::Interconnect, "read-1") != nullptr ||
                                 string_list_has(bus, node_, "interconnect-names", "read-1");
    ConstByteView flag;
    config->skip_clocks_and_resets = bus && bus->property(node_, "nvidia,skip-clk-rsts", &flag);
    config->bpmp = __atomic_load_n(&g_bpmp, __ATOMIC_ACQUIRE);

    // The DCE node (3.1, 3.2).
    const driver::PlatformDevice* dce = nullptr;
    if (bus) {
      static constexpr StringView kDce234[] = {"nvidia,tegra234-dce"};
      static constexpr StringView kDce264[] = {"nvidia,tegra264-dce", "nvidia,tegra256-dce"};
      for (StringView compatible : t264 ? ArrayView<const StringView>(kDce264) : ArrayView<const StringView>(kDce234)) {
        if ((dce = bus->find_compatible(compatible)) != nullptr) break;
      }
    }
    if (!dce) [[unlikely]] return "no DCE node";
    if (!dce->enabled) [[unlikely]] return "the DCE node is disabled";
    if (dce->range_count == 0) [[unlikely]] return "no DCE register window";
    NvTegraDce::Config& d = config->dce;
    d.soc = t264 ? NvTegraDceSoc::Tegra264 : NvTegraDceSoc::Tegra234;
    d.registers = driver::driver_register_space(services_, dce->ranges[0].base, dce->ranges[0].bytes, dce_storage_);
    if (!d.registers) [[unlikely]] return "the DCE registers could not be mapped";
    d.allocator = services_.allocator;
    d.time = services_.time;
    d.interrupts = services_.interrupts;
    // The mailbox interrupt: "dce-sm0" (Tegra234), "dce-smb-0" (Tegra264), else a node's only line.
    const driver::PlatformInterrupt* line = dce->interrupt("dce-sm0");
    if (!line) line = dce->interrupt("dce-smb-0");
    if (!line && dce->interrupt_count == 1) line = &dce->interrupts[0];
    if (line) {
      d.has_line = true;
      d.line = line->number;
      d.level = line->level;
      d.active_high = line->active_high;
    }
    // Its stream id: the first cell of its `iommus`, else the Tegra234 platform data's 0x08 (5.6).
    const driver::PlatformReference* stream = dce->reference(driver::PlatformReferenceKind::Iommu, StringView());
    if (stream && stream->cell_count) d.stream_id = stream->cells[0] & 0xFF;
    else if (!t264) d.stream_id = 0x08;
    else [[unlikely]] return "no DCE stream id";
    // 8.1: 39-bit DMA through the DCE's own domain. Without the IOMMU service the SMMU is left as the firmware set it (bypass on the boards the
    // document describes).
    if (stream && nv_tegra_iommu()) {
      if (!iommu_.open(nv_tegra_iommu(), *dce, 39)) [[unlikely]] return "the DCE's IOMMU domain could not be set up";
      d.iommu = &iommu_;
    }
    return nullptr;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace nvdisplay_storage_, dce_storage_;
  NvTegraGpuIommuDomain iommu_;   // (before the display: it outlives what is mapped in it)
  NvTegraDceDisplay display_;
  FixedString<192> status_;
};

UniquePointer<driver::IDriverInstance> create_dce_display(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<NvTegraDceDisplayDriver>(*services.allocator, context);
}

UniquePointer<driver::IDriverInstance> create_gpu(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<NvTegraGpuDriver>(*services.allocator, context);
}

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

void set_nv_tegra_iommu(INvTegraIommu* iommu) { __atomic_store_n(&g_iommu, iommu, __ATOMIC_RELEASE); }
INvTegraIommu* nv_tegra_iommu() { return __atomic_load_n(&g_iommu, __ATOMIC_ACQUIRE); }

NvTegraIovaSpace* nv_tegra_shared_domain(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  return static_cast<NvTegraHost1xDriver&>(instance).shared_domain();
}

NvTegraMemoryContexts* nv_tegra_memory_contexts(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  return static_cast<NvTegraHost1xDriver&>(instance).memory_contexts();
}

NvTegraEngine* nv_tegra_engine(driver::IDriverInstance& instance, uint32_t host1x_class) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  return static_cast<NvTegraHost1xDriver&>(instance).engine(host1x_class);
}

NvTegraVideoDevice* nv_tegra_video_device(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  NvTegraVideoDevice& video = static_cast<NvTegraHost1xDriver&>(instance).video();
  return video.running() ? &video : nullptr;
}

NvTegraVic* nv_tegra_vic(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  NvTegraVic& vic = static_cast<NvTegraHost1xDriver&>(instance).vic();
  return vic.running() ? &vic : nullptr;
}

NvTegraJpegDevice* nv_tegra_jpeg_device(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  NvTegraJpegDevice& jpeg = static_cast<NvTegraHost1xDriver&>(instance).jpeg();
  return jpeg.running() ? &jpeg : nullptr;
}

NvTegraNvencDevice* nv_tegra_nvenc_device(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kInstanceName))) return nullptr;
  NvTegraNvencDevice& nvenc = static_cast<NvTegraHost1xDriver&>(instance).nvenc();
  return nvenc.running() ? &nvenc : nullptr;
}

NvTegraGpuDevice* nv_tegra_gpu_device(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kGpuInstanceName))) return nullptr;
  return &static_cast<NvTegraGpuDriver&>(instance).device();
}

void set_nv_tegra_gpu_platform(INvTegraSocFuses* fuses, INvTegraPmc* pmc, INvTegraCpuMapper* cpu) {
  __atomic_store_n(&g_gpu_fuses, fuses, __ATOMIC_RELEASE);
  __atomic_store_n(&g_gpu_pmc, pmc, __ATOMIC_RELEASE);
  __atomic_store_n(&g_gpu_cpu_mapper, cpu, __ATOMIC_RELEASE);
}

ArrayView<const StringView> gpu_compatibles() { return ArrayView<const StringView>(kGpuCompatible); }

ArrayView<const StringView> dce_display_compatibles() { return ArrayView<const StringView>(kDceDisplayCompatible); }

NvTegraDceDisplay* nv_tegra_dce_display(driver::IDriverInstance& instance) {
  if (!StringView(instance.name()).equals(StringView(kDceDisplayInstanceName))) return nullptr;
  return &static_cast<NvTegraDceDisplayDriver&>(instance).dce_display();
}

void set_nv_tegra_bpmp(INvTegraBpmp* bpmp) { __atomic_store_n(&g_bpmp, bpmp, __ATOMIC_RELEASE); }

void register_nv_tegra(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv-tegra-host1x";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible);
  description.create = &create;
  (void)registry.add(description);
  driver::DriverDescription gpu;
  gpu.name = "nv-tegra-gpu";
  gpu.kind = driver::DriverKind::Gpu;
  gpu.compatible = ArrayView<const StringView>(kGpuCompatible);
  gpu.create = &create_gpu;
  (void)registry.add(gpu);
  driver::DriverDescription display;
  display.name = "nv-tegra-display";
  display.kind = driver::DriverKind::Gpu;
  display.compatible = ArrayView<const StringView>(kDceDisplayCompatible);
  display.create = &create_dce_display;
  (void)registry.add(display);
}

}  // namespace hardware::nv_tegra
