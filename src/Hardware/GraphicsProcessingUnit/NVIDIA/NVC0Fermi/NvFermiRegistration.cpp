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
// The instance sizes BAR0, BAR1 and the instance BAR (4.1), turns memory decoding on, opens BAR0 through driver_register_space() and
// starts NvFermiDevice. It offers a probe (name, VRAM size, temperature). A failed start restores the command register.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegistration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_fermi {

namespace {

constexpr uint16_t kPciCommand = 0x04;
constexpr uint32_t kPciCommandMemory = 1u << 1;
constexpr uint8_t kPciCapabilityExpress = 0x10;
constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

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
    return bring_up();
  }
  void stop() override { tear_down(); }
  bool suspend() override {
    if (device_) device_->stop();
    return true;
  }
  bool resume() override {
    if (!device_) return false;
    if (!device_->running()) {
      // stop() by suspend(): start again, the chip may have lost everything.
      NvFermiDeviceConfig config;
      config.big_endian_host = kBigEndianHost;
      config.pcie = pcie_;
      if (device_->start(config) != NvFermiStatus::Ok) [[unlikely]] return refuse(device_->status());
      return true;
    }
    if (device_->resume() != NvFermiStatus::Ok) [[unlikely]] return refuse(device_->status());
    return true;
  }
  IGpuProbe* probe() override { return device_ && device_->running() ? this : nullptr; }

  // IGpuProbe. The instance is started by the host before the pool asks, so start() here only reports.
  uint64_t vram_bytes() const override { return device_ && device_->running() ? device_->fb().vram.size : 0; }
  int32_t temperature_millicelsius() override {
    uint32_t celsius = 0;
    if (!device_ || device_->temperature(&celsius) != NvFermiStatus::Ok) return -1;
    return celsius > static_cast<uint32_t>(INT32_MAX / 1000) ? INT32_MAX : static_cast<int32_t>(celsius * 1000);
  }

 private:
  [[nodiscard]] bool refuse(const char* text) {
    status_ = text;
    tear_down();
    return false;
  }

  bool bring_up() {
    const driver::DriverServices& services = context_.services;
    if (!context_.is_pci() || services.pci == nullptr) [[unlikely]] return refuse("pci: no PCI bus");
    const IPciBus& pci = *services.pci;
    const PciAddress address = context_.pci_device.address;
    NvFermiBarLayout bars;
    const NvFermiStatus sized = nvf_size_bars(pci, address, &bars);
    if (sized != NvFermiStatus::Ok) [[unlikely]] return refuse("pci: the BARs are not those of a Fermi board (4.1)");
    command_ = pci.read32(address, kPciCommand) & 0xffffu;
    command_saved_ = true;
    pci.write32(address, kPciCommand, command_ | kPciCommandMemory);
    driver::IRegisterSpace* bar0 = driver::driver_register_space(services, bars.bar0.base, bars.bar0.bytes, bar0_storage_);
    if (bar0 == nullptr) [[unlikely]] return refuse("pci: BAR0 not mapped");
    device_ = UniquePointer<NvFermiDevice>::make(*services.allocator, *bar0, *services.time);
    if (!device_) [[unlikely]] return refuse("out of memory");
    pcie_ = pci.find_capability(address, kPciCapabilityExpress) != 0;
    NvFermiDeviceConfig config;
    config.big_endian_host = kBigEndianHost;
    config.pcie = pcie_;
    if (device_->start(config) != NvFermiStatus::Ok) [[unlikely]] return refuse(device_->status());
    name_ = device_->chip().code_name;
    return true;
  }

  void tear_down() {
    if (device_) device_->stop();
    device_.reset();
    if (command_saved_) context_.services.pci->write32(context_.pci_device.address, kPciCommand, command_);
    command_saved_ = false;
  }

  driver::DriverBindContext context_;
  uint32_t command_ = 0;
  bool command_saved_ = false;
  bool pcie_ = true;
  driver::MmioRegisterSpace bar0_storage_;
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
