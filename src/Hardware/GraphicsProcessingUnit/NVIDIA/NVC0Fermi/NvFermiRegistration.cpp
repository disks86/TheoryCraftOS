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
// and starts NvFermiDevice. It offers a probe (name, VRAM size, temperature). A failed start restores the command register and turns MSI
// off. After a suspend the device starts again with the VBIOS init scripts run (VideoBios section 7).
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegistration.hpp"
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
    config.firmware = services.firmware;   // NVIDIA's PGRAPH firmware (8.2); without it PGRAPH stays off
    // The driving tier needs the start of BAR1 (the USERD array) and the instance BAR; without them the device is a probe.
    if (bars.bar1.bytes >= kNvfBar1Window) {
      config.bar1 = driver::driver_register_space(services, bars.bar1.base, kNvfBar1Window, bar1_storage_);
      if (config.bar1 != nullptr) config.instance_view = map_instance_bar(bars);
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
    return true;
  }

  void tear_down() {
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
