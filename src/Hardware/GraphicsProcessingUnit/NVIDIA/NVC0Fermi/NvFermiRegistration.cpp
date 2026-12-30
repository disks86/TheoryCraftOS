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

// register_nv_fermi(): the Fermi family as a driver unit (docs/Hardware/Nvidia/NVC0Fermi.md sections 1 and 4; DriverArchitecture.md
// 3.14). The description matches vendor 0x10de, the display sub-classes 0x00 and 0x02 of class 0x03 and the core PCI ID blocks of
// table 1.5 (GF108's two); the identification from BOOT0 then refuses whatever is not one of the nine chips of 1.1.
//
// The instance sizes BAR0, BAR1 and the instance BAR (4.1), turns memory decoding and bus mastering on, opens BAR0 and the start of BAR1
// through driver_register_space(), maps the instance BAR, sets up MSI through a message line where the image has one (polling otherwise)
// and the part of BAR1 after the USERD array that the scanout area uses (uncached: IRegisterMapper maps registers), and starts
// NvFermiDevice. It offers a probe (name, VRAM size, temperature), the SM 2.x shader compiler (shader_backend()) and, when the display
// came up, the display (display()), the 3D device (graphics_device()) and the video decoder (video_codec()). A failed start restores the command register and turns MSI
// off. After a suspend the device starts again with the VBIOS init scripts run (VideoBios section 7).
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/Mmio.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_fermi {

namespace {

constexpr uint16_t kPciCommand = 0x04;
constexpr uint32_t kPciCommandMemory = 1u << 1;
constexpr uint32_t kPciCommandMaster = 1u << 2;   // PFIFO, the BAR2 tables and the fences are read and written by the GPU
constexpr uint8_t kPciCapabilityExpress = 0x10;
constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

// The instance BAR as bytes: the one place a mapped aperture becomes a pointer. Safe because the window stays mapped (uncached) until the
// instance stops, the view is exactly as long as the mapping, and nothing reads it after stop() (the device is gone by then).
ByteView mapped_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}

#if defined(__x86_64__)
// The message address of core 0: the local APIC's MSI window (0xfee00000 | APIC id << 12). False for an id a message cannot carry.
bool msi_address(uint64_t* address) {
  const uint64_t apic_id = kernel::core_hardware_id(0);
  if (apic_id > 0xff) [[unlikely]] return false;
  *address = 0xfee00000ull | (apic_id << 12);
  return true;
}
#endif

#if defined(NVF_GRAPHICS_DEVICE) || defined(NVF_VIDEO_CODEC)
// The BAR1 ranges after the scanout window: the 3D device's CPU areas (at most kGraphicsBar1Bytes), then the video decoder's (at most
// kVideoBar1Bytes, from kVideoBar1Start whatever the 3D device got, so the two never overlap).
constexpr uint64_t kGraphicsBar1Start = kNvfBar1Window + kNvfScanoutBytes;
constexpr uint64_t kGraphicsBar1Bytes = 64ull << 20;
#if defined(NVF_VIDEO_CODEC)
constexpr uint64_t kVideoBar1Start = kGraphicsBar1Start + kGraphicsBar1Bytes;
constexpr uint64_t kVideoBar1Bytes = 32ull << 20;
constexpr uint64_t kVideoBar1Minimum = 8ull << 20;
#endif

// The CPU's view of one range: one uncached mapping made when its user is first asked for.
class NvFermiBar1Range final : public INvFermiBar1Window {
 public:
  void set(uint64_t start, ByteView view) {
    start_ = start;
    view_ = view;
  }
  ByteView bar1_view(uint64_t bar1, uint64_t bytes) override {
    if (bar1 < start_ || bar1 - start_ > view_.size() || bytes > view_.size() - (bar1 - start_)) [[unlikely]] return ByteView();
    return view_.subview(bar1 - start_, bytes);
  }
  bool mapped() const { return !view_.empty(); }

 private:
  uint64_t start_ = 0;
  ByteView view_;
};
#endif

class NvFermiInstance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit NvFermiInstance(const driver::DriverBindContext& context) : context_(context) {}
  ~NvFermiInstance() { stop(); }
  NvFermiInstance(const NvFermiInstance&) = delete;
  NvFermiInstance& operator=(const NvFermiInstance&) = delete;

  // IDriverInstance and IGpuProbe share name() and status().
  const char* name() const override { return name_; }
  const char* status() const override { return device_ ? device_->status() : status_; }

  bool start() override {
    if (device_) return device_->running();
    return bring_up(false);
  }
  void stop() override { tear_down(); }
  bool suspend() override {
    // Nothing in VRAM or on the GPU is relied on across a sleep: the device stops (channels killed, fences failed) and starts again.
    tear_down();
    status_ = "suspended";
    // VideoBios section 7: the devinit state does not survive a suspend on Fermi; resume runs the init scripts again.
    repost_ = nv_vbios::resume_action(chipset_, nv_vbios::NvVbiosSleep::Suspend) == nv_vbios::NvVbiosResumeAction::Post;
    return true;
  }
  bool resume() override {
    if (device_) return device_->running();
    const bool ok = bring_up(repost_);
    if (ok) repost_ = false;
    return ok;
  }
  IGpuProbe* probe() override { return device_ && device_->running() ? this : nullptr; }
  // The display (section 12): the framebuffer and monitors of NvFermiDisplayEngine, while the device drives it.
  IGraphicsProcessingUnit* display() override { return device_ && device_->running() ? device_->display_device() : nullptr; }
  // The SM 2.x compiler of the chip (11.5: the ShaderIsa unit's NvIsaPreVoltaBackend for its generation), while the device runs.
  gpu::IShaderBackend* shader_backend() override {
    return device_ && device_->running() && backend_.has_value() ? &backend_.value() : nullptr;
  }

#if defined(NVF_GRAPHICS_DEVICE)
  // The 3D device of I7 (NvFermiGraphicsDevice), made when first asked for while the device drives with PGRAPH up, presenting into the
  // display's scanout area when the display runs. Null when it cannot run (no PGRAPH firmware, no BAR1 room) or after it was lost; it
  // goes with stop() and suspend() and is made again after a resume.
  graphics::IGraphicsDevice* graphics_device() override {
    if (!device_ || !device_->running() || device_->tier() != NvFermiTier::Driving || !device_->engines_up().gr) return nullptr;
    if (!graphics_ && !graphics_failed_) make_graphics();
    if (!graphics_ || !graphics_->ready()) return nullptr;
    update_present_surface();
    return graphics_.get();
  }
#endif

#if defined(NVF_VIDEO_CODEC)
  // The video decoder of L2/L3 (NvFermiVideoCodec: H.264, VC-1 and MPEG-1/2 on MSVLD, MSPDEC and MSPPP), made when first asked for while the
  // device drives with all three video engines up. Null when it cannot run (no video engines, on VP4 no vuc file, no BAR1 room); it is
  // detached (every open session's hardware given back) and goes with stop() and suspend(), and is made again after a resume.
  IVideoCodecDevice* video_codec() override {
    if (!device_ || !device_->running() || device_->tier() != NvFermiTier::Driving) return nullptr;
    if (!video_ && !video_failed_) make_video();
    return video_ ? video_.get() : nullptr;
  }
#endif

  // IGpuProbe. The instance is started by the host before the pool asks, so start() here only reports.
  uint64_t vram_bytes() const override { return device_ && device_->running() ? device_->fb().vram.size : 0; }
  int32_t temperature_millicelsius() override {
    uint32_t celsius = 0;
    if (!device_ || device_->temperature(&celsius) != NvFermiStatus::Ok) return -1;
    return celsius > static_cast<uint32_t>(INT32_MAX / 1000) ? INT32_MAX : static_cast<int32_t>(celsius * 1000);
  }

  // For the tests: the device behind the instance (null while stopped).
  NvFermiDevice* device() { return device_.get(); }

 private:
  [[nodiscard]] bool refuse(const char* text) {
    status_ = text;
    tear_down();
    return false;
  }

  // The instance BAR mapped for the CPU (instance memory, 9.5); empty when it cannot be mapped.
  ByteView map_instance_bar(const NvFermiBarLayout& bars) {
    const driver::DriverServices& services = context_.services;
    MmioRegion region;
    if (services.registers == nullptr || !services.registers->map_registers(bars.bar2.base, bars.bar2.bytes, &region) ||
        region.length() < bars.bar2.bytes) [[unlikely]] {
      return ByteView();
    }
    return mapped_bytes(region).first(bars.bar2.bytes);
  }

  // The CPU's view of BAR1 from kNvfBar1Window, as long as the largest scanout area (kNvfScanoutBytes) or what BAR1 has; empty when it
  // cannot be mapped (the device then runs without its display).
  ByteView map_scanout_bar(const NvFermiBarLayout& bars) {
    const driver::DriverServices& services = context_.services;
    if (services.registers == nullptr || bars.bar1.bytes <= kNvfBar1Window) return ByteView();
    const uint64_t rest = bars.bar1.bytes - kNvfBar1Window;
    const uint64_t bytes = rest < kNvfScanoutBytes ? rest : kNvfScanoutBytes;
    MmioRegion region;
    if (!services.registers->map_registers(bars.bar1.base + kNvfBar1Window, bytes, &region) || region.length() < bytes) return ByteView();
    return mapped_bytes(region).first(bytes);
  }

  // MSI through a message line (4.3: one interrupt; x86-64 delivers only message interrupts, the other images none: 3.11). False: poll.
  bool set_up_msi(uint32_t* line) {
#if defined(__x86_64__)
    const driver::DriverServices& services = context_.services;
    if (services.interrupts == nullptr) return false;
    const Optional<driver::IInterruptLines::MessageLine> message = services.interrupts->allocate_message_line();
    uint64_t address = 0;
    if (!message.has_value() || message.value().vector > 0xffff || !msi_address(&address)) return false;
    msi_.emplace(*services.pci);
    if (!msi_.value().enable(context_.pci_device.address, address, static_cast<uint16_t>(message.value().vector))) {
      msi_.reset();
      return false;
    }
    *line = message.value().number;
    return true;
#else
    (void)line;
    return false;
#endif
  }

  bool bring_up(bool force_post) {
    const driver::DriverServices& services = context_.services;
    if (!context_.is_pci() || services.pci == nullptr) [[unlikely]] return refuse("pci: no PCI bus");
    const IPciBus& pci = *services.pci;
    const PciAddress address = context_.pci_device.address;
    NvFermiBarLayout bars;
    const NvFermiStatus sized = nvf_size_bars(pci, address, &bars);
    if (sized != NvFermiStatus::Ok) [[unlikely]] return refuse("pci: the BARs are not those of a Fermi board (4.1)");
    command_ = pci.read32(address, kPciCommand) & 0xffffu;
    command_saved_ = true;
    pci.write32(address, kPciCommand, command_ | kPciCommandMemory | kPciCommandMaster);
    driver::IRegisterSpace* bar0 = driver::driver_register_space(services, bars.bar0.base, bars.bar0.bytes, bar0_storage_);
    if (bar0 == nullptr) [[unlikely]] return refuse("pci: BAR0 not mapped");
    device_ = UniquePointer<NvFermiDevice>::make(*services.allocator, *services.allocator, *bar0, *services.time);
    if (!device_) [[unlikely]] return refuse("out of memory");
    pcie_ = pci.find_capability(address, kPciCapabilityExpress) != 0;
    NvFermiDeviceConfig config;
    config.big_endian_host = kBigEndianHost;
    config.pcie = pcie_;
    config.force_post = force_post;
    config.vbios.ids.vendor = context_.pci_device.vendor_id;
    config.vbios.ids.device = context_.pci_device.device_id;
    config.bars = bars;
    bars_ = bars;
    config.firmware = services.firmware;   // NVIDIA's PGRAPH firmware (8.2); without it PGRAPH stays off
    // The driving tier needs the start of BAR1 (the USERD array) and the instance BAR; without them the device is a probe.
    if (bars.bar1.bytes >= kNvfBar1Window) {
      config.bar1 = driver::driver_register_space(services, bars.bar1.base, kNvfBar1Window, bar1_storage_);
      if (config.bar1 != nullptr) config.instance_view = map_instance_bar(bars);
      if (config.bar1 != nullptr) config.bar1_scanout = map_scanout_bar(bars);
    }
    uint32_t line = 0;
    if (config.bar1 != nullptr && !config.instance_view.empty() && set_up_msi(&line)) {
      config.interrupts = services.interrupts;
      config.line = line;
      config.line_level = false;   // a message is an edge
      config.msi = true;
    }
    if (device_->start(config) != NvFermiStatus::Ok) [[unlikely]] return refuse(device_->status());
    chipset_ = device_->chip().chipset;
    name_ = device_->chip().code_name;
    nv_isa::Generation generation;
    if (nvf_shader_generation(device_->chip(), &generation) == NvFermiStatus::Ok) backend_.emplace(*services.allocator, generation);
    return true;
  }

#if defined(NVF_GRAPHICS_DEVICE)
  void make_graphics() {
    graphics_failed_ = true;   // one attempt per bring-up
    const driver::DriverServices& services = context_.services;
    const uint64_t aperture = device_->bar1_bytes();
    if (services.registers == nullptr || aperture <= kGraphicsBar1Start + (8ull << 20)) [[unlikely]] return;
    const uint64_t rest = aperture - kGraphicsBar1Start;
    const uint64_t bytes = rest < kGraphicsBar1Bytes ? rest : kGraphicsBar1Bytes;
    if (!bar1_range_.mapped()) {
      MmioRegion region;
      if (!services.registers->map_registers(bars_.bar1.base + kGraphicsBar1Start, bytes, &region) || region.length() < bytes) [[unlikely]]
        return;
      bar1_range_.set(kGraphicsBar1Start, mapped_bytes(region).first(bytes));
    }
    NvFermiGdConfig config;
    config.bar1_start = kGraphicsBar1Start;
    config.bar1_bytes = bytes;
    // The block: a quarter of VRAM, at most 256 MiB, at least what the device needs.
    const uint64_t quarter = (device_->vram_bytes() / 4) & ~uint64_t{(128 * 1024) - 1};
    config.pool_bytes = quarter > (256ull << 20) ? (256ull << 20) : quarter < (16ull << 20) ? (16ull << 20) : quarter;
    graphics_ = UniquePointer<NvFermiGraphicsDevice>::make(*services.allocator, *services.allocator, *device_, bar1_range_, config);
    if (!graphics_ || !graphics_->initialize()) [[unlikely]] {
      graphics_.reset();
      return;
    }
    graphics_failed_ = false;
  }
  // The display's picture as present()'s target: the scanout area at the EVO pitch of the current width.
  void update_present_surface() {
    IGraphicsProcessingUnit* display = device_->display_device();
    uint64_t vram = 0, bytes = 0;
    if (display == nullptr || !device_->display_scanout(&vram, &bytes)) return;
    NvFermiGdPresentSurface surface;
    surface.vram_offset = vram;
    surface.width = display->width();
    surface.height = display->height();
    surface.pitch = nv_evo::nv_evo_framebuffer_pitch(surface.width);
    if (uint64_t{surface.pitch} * surface.height > bytes) return;
    (void)graphics_->set_present_surface(surface);
  }
#endif

#if defined(NVF_VIDEO_CODEC)
  void make_video() {
    video_failed_ = true;   // one attempt per bring-up
    const driver::DriverServices& services = context_.services;
    const uint64_t aperture = device_->bar1_bytes();
    if (services.registers == nullptr || aperture < kVideoBar1Start + kVideoBar1Minimum) [[unlikely]] return;
    const uint64_t rest = (aperture - kVideoBar1Start) & ~uint64_t{0xfff};
    const uint64_t bytes = rest < kVideoBar1Bytes ? rest : kVideoBar1Bytes;
    if (!video_range_.mapped()) {
      MmioRegion region;
      if (!services.registers->map_registers(bars_.bar1.base + kVideoBar1Start, bytes, &region) || region.length() < bytes) [[unlikely]]
        return;
      video_range_.set(kVideoBar1Start, mapped_bytes(region).first(bytes));
    }
    video_ = UniquePointer<NvFermiVideoCodec>::make(*services.allocator, *services.allocator, *device_, video_range_);
    NvFermiVdConfig config;
    config.bar1_start = kVideoBar1Start;
    config.bar1_bytes = bytes;
    config.firmware = services.firmware;   // the VP4 vuc files (Video.md 2)
    if (!video_ || !video_->initialize(config)) {
      video_.reset();
      return;
    }
    video_failed_ = false;
  }
#endif

  void tear_down() {
#if defined(NVF_VIDEO_CODEC)
    // Before the device: every open session's channel and memory go back to a running device; the sessions then refuse their work.
    if (video_) video_->detach();
    video_.reset();
    video_failed_ = false;
#endif
#if defined(NVF_GRAPHICS_DEVICE)
    graphics_.reset();   // before the device: its channel and memory go back to a running device
    graphics_failed_ = false;
#endif
    backend_.reset();
    if (device_) device_->stop();
    device_.reset();
#if defined(__x86_64__)
    msi_.reset();   // MSI off, the legacy pin back
#endif
    if (command_saved_) context_.services.pci->write32(context_.pci_device.address, kPciCommand, command_);
    command_saved_ = false;
  }

  driver::DriverBindContext context_;
  uint32_t command_ = 0;
  bool command_saved_ = false;
  bool pcie_ = true;
  bool repost_ = false;
  uint16_t chipset_ = 0;
  driver::MmioRegisterSpace bar0_storage_;
  driver::MmioRegisterSpace bar1_storage_;
#if defined(__x86_64__)
  Optional<PciMsi> msi_;
#endif
  UniquePointer<NvFermiDevice> device_;
  Optional<nv_isa::NvIsaPreVoltaBackend> backend_;
  NvFermiBarLayout bars_;
#if defined(NVF_GRAPHICS_DEVICE)
  NvFermiBar1Range bar1_range_;
  UniquePointer<NvFermiGraphicsDevice> graphics_;
  bool graphics_failed_ = false;
#endif
#if defined(NVF_VIDEO_CODEC)
  NvFermiBar1Range video_range_;
  UniquePointer<NvFermiVideoCodec> video_;
  bool video_failed_ = false;
#endif
  const char* name_ = "NVIDIA Fermi";
  const char* status_ = "not started";
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || !context.is_pci()) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<NvFermiInstance>(*services.allocator, context);
}

// The ID blocks of table 1.5 are aligned blocks of 32: one mask each, times the two display sub-classes.
constexpr uint16_t kChipsets[] = {0xc0, 0xc1, 0xc3, 0xc4, 0xc8, 0xce, 0xcf, 0xd7, 0xd9};
constexpr uint32_t kMaxMatches = 2 * 2 * sizeof(kChipsets) / sizeof(kChipsets[0]);
driver::PciMatch g_matches[kMaxMatches];

}  // namespace

uint32_t nvf_pci_matches(ArrayView<driver::PciMatch> out) {
  uint32_t n = 0;
  const auto add = [&](uint16_t first, uint16_t last) {
    const uint32_t span = uint32_t{last} - first + 1u;
    // A block that is not one aligned power-of-two range would need several patterns; table 1.5 has none.
    if (first == 0 || last < first || (span & (span - 1)) != 0 || (first & (span - 1)) != 0) [[unlikely]] return;
    constexpr uint8_t kSubClasses[] = {0x00, 0x02};
    for (uint8_t sub_class : kSubClasses) {
      if (n >= out.size()) [[unlikely]] return;
      driver::PciMatch& m = out[n++];
      m.vendor = kNvfPciVendor;
      m.device = first;
      m.device_mask = static_cast<uint16_t>(~(span - 1));
      m.class_code = 0x03;
      m.subclass = sub_class;
    }
  };
  for (uint16_t chipset : kChipsets) {
    NvFermiChip chip;
    if (!nvf_describe_chip(chipset, 0, &chip)) [[unlikely]] continue;
    add(chip.die.pci_first, chip.die.pci_last);
    if (chip.die.pci_first_2 != 0) add(chip.die.pci_first_2, chip.die.pci_last_2);
  }
  return n;
}

void register_nv_fermi(driver::DriverRegistry& registry) {
  // Filled once, at registration (single-threaded, at boot); the registry keeps the view.
  const uint32_t count = nvf_pci_matches(g_matches);
  driver::DriverDescription description;
  description.name = "nv-fermi";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(g_matches, count);
  description.create = &create;
  description.priority = 1;   // over a generic NVIDIA probe for the same ids
  (void)registry.add(description);
}

}  // namespace hardware::nv_fermi
