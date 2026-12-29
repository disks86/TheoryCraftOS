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

// register_nv30(): the NV30/NV40 family as a driver unit (docs/Hardware/DriverArchitecture.md; docs/Hardware/Nvidia/NV30NV40.md sections
// 1, 4 and 7). The description has one pattern per device id of NV30NV40.PciIds.md (vendor 0x10de, display class 0x03); the identification
// of section 1 then refuses anything BOOT0 does not name as a chip of the family.
//
// The instance: BAR0 sized and mapped, memory decoding and bus mastering on (the command register is put back at stop), the chip read for
// the BAR rule of section 4 (BAR2 only on Curie), BAR1 and BAR2 mapped, then Nv30Device::start (section 7). Interrupts: MSI where
// nv30_msi_allowed() lets the board use it and the platform hands out a message line, else the handler polls. The instance offers a
// probe (identification, VRAM size and the on-die sensor) and the shader compiler of section 11 (Nv30ShaderBackend: the Rankine
// encoding on NV30-NV36, the Curie one on every Curie chip); display, channels and 3D are not offered yet (status file, I2, K2, L2).
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30ShaderCompiler.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

namespace {

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;
constexpr uint16_t kPciCommand = 0x04;
constexpr uint16_t kPciSubsystem = 0x2c;

// The board's MSI capability as the interrupt handler wants it (section 4: one vector, the x86 message address of the boot core).
class Nv30PciMsi final : public Nv30MessageTarget {
 public:
  Nv30PciMsi(const IPciBus& bus, PciAddress function, uint64_t destination) : msi_(bus), function_(function), destination_(destination) {}
  ~Nv30PciMsi() { clear_message(); }
  Nv30PciMsi(const Nv30PciMsi&) = delete;
  Nv30PciMsi& operator=(const Nv30PciMsi&) = delete;

  bool program_message(uint32_t vector) override {
#if defined(__x86_64__) || defined(__i386__)
    // The x86 message address: 0xfee00000 with the destination APIC id in bits 19:12 (8 bits in physical destination mode).
    if (vector > 0xff || destination_ > 0xff) [[unlikely]] return false;
    return msi_.enable(function_, 0xfee00000ull | destination_ << 12, static_cast<uint16_t>(vector));
#else
    // No platform here numbers PCI messages with a fixed address (DriverArchitecture.md section 12): allocate_message_line() is empty, so
    // this is not reached with a line.
    (void)vector;
    (void)function_;
    (void)destination_;
    return false;
#endif
  }
  void clear_message() override { msi_.disable(); }

 private:
  PciMsi msi_;
  PciAddress function_;
  uint64_t destination_;
};

class Nv30Instance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit Nv30Instance(const driver::DriverBindContext& context) : context_(context), device_(*context.services.allocator) {
    (void)status_.assign("not started");
  }
  ~Nv30Instance() { tear_down(); }
  Nv30Instance(const Nv30Instance&) = delete;
  Nv30Instance& operator=(const Nv30Instance&) = delete;

  // IDriverInstance and IGpuProbe share name(), status(), start() and resume().
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (device_.running()) return true;
    return bring_up(false);
  }
  void stop() override {
    tear_down();
    (void)status_.assign("stopped");
  }
  bool suspend() override {
    if (!device_.running()) return true;
    // Section 15: the engines stop first; a device that does not go quiet keeps running.
    const Nv30Status quiet = device_.suspend();
    if (quiet != Nv30Status::Ok) [[unlikely]] {
      (void)status_.assign("running: the engines did not go idle for suspend");
      return false;
    }
    release_pci();
    suspended_ = true;
    (void)status_.assign("suspended");
    return true;
  }
  bool resume() override {
    if (device_.running()) return true;
    // After a sleep or a power cut the VBIOS rule applies: POST again (VRAM timings and PLLs are lost), then the whole bring-up.
    const bool force_post = suspended_;
    device_.stop();
    const bool ok = bring_up(force_post);
    if (ok) suspended_ = false;
    return ok;
  }
  IGpuProbe* probe() override { return device_.running() ? this : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return device_.running() && shaders_.has_value() ? &shaders_.value() : nullptr; }

  // IGpuProbe.
  uint64_t vram_bytes() const override { return device_.running() ? device_.memory().vram_bytes : 0; }
  int32_t temperature_millicelsius() override {
    const Optional<int32_t> value = device_.temperature_millicelsius();
    return value.has_value() ? value.value() : -1;
  }

 private:
  [[nodiscard]] bool refuse(const char* text) {
    (void)status_.assign(text);
    tear_down();
    return false;
  }
  [[nodiscard]] bool refuse_step() {
    status_.clear();
    (void)status_.append(nv30_step_name(device_.failed_step()));
    (void)status_.append(": ");
    (void)status_.append(nv30_status_name(device_.failed_status()));
    release_pci();
    return false;
  }

  [[nodiscard]] bool bring_up(bool force_post) {
    const driver::DriverServices& services = context_.services;
    if (!context_.is_pci() || services.pci == nullptr) [[unlikely]] return refuse("pci: no PCI bus");
    const IPciBus& pci = *services.pci;
    const PciAddress function = context_.pci_device.address;

    // BAR0 first: the BAR rule of section 4 depends on the chip, which only BAR0 tells.
    Nv30PciBar bar0_bar;
    if (!nv30_pci_size_bar(pci, function, 0, &bar0_bar) || bar0_bar.bytes < kNv30Bar0Bytes) [[unlikely]] return refuse("pci: BAR0 missing");
    command_ = static_cast<uint16_t>(pci.read32(function, kPciCommand));
    command_saved_ = true;
    nv30_pci_enable(pci, function);
    driver::IRegisterSpace* bar0 = driver::driver_register_space(services, bar0_bar.base, kNv30Bar0Bytes, bar0_storage_);
    if (bar0 == nullptr) [[unlikely]] return refuse("pci: BAR0 not mapped");
    Nv30Endian endian;
    Nv30Identity identity;
    if (nv30_set_endianness(*bar0, kBigEndianHost, &endian) != Nv30Status::Ok || nv30_identify(*bar0, &identity) != Nv30Status::Ok) [[unlikely]] {
      return refuse("identification: the chip does not answer");
    }
    const Optional<Nv30Chip> chip = nv30_describe_chip(identity.chipset);
    if (!chip.has_value()) [[unlikely]] return refuse("identification: not a chip of the NV30/NV40 family");
    Nv30PciBars bars;
    if (nv30_pci_bars(chip.value(), pci, function, &bars) != Nv30Status::Ok) [[unlikely]] return refuse("pci: BAR0 or BAR1 missing");

    Nv30DeviceConfig config;
    config.allocator = services.allocator;
    config.bar0 = bar0;
    config.bar1 = driver::driver_register_space(services, bars.vram.base, bars.vram.bytes, bar1_storage_);
    config.bar2 = bars.has_instance ? driver::driver_register_space(services, bars.instance.base, bars.instance.bytes, bar2_storage_) : nullptr;
    config.time = services.time;
    config.lines = services.interrupts;
    config.pci = &pci;
    config.function = function;
    config.pci_device = context_.pci_device.device_id;
    const uint32_t subsystem = pci.read32(function, kPciSubsystem);
    config.subsystem_vendor = static_cast<uint16_t>(subsystem);
    config.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
    config.bar1_bytes = bars.vram.bytes;
    config.pcie = pci.find_capability(function, 0x10) != 0;   // the PCI Express capability
    config.host_big_endian = kBigEndianHost;
    if (services.interrupts != nullptr) {
      msi_.emplace(pci, function, kernel::core_hardware_id(0));
      config.message = &msi_.value();
    }
    if (device_.start(config, force_post) != Nv30Status::Ok) [[unlikely]] {
      msi_.reset();
      return refuse_step();
    }
    shaders_.reset();
    shaders_.emplace(*services.allocator, device_.chip().rankine ? Nv30ShaderIsa::Rankine : Nv30ShaderIsa::Curie);
    describe();
    return true;
  }

  void describe() {
    const Nv30Chip& chip = device_.chip();
    name_.clear();
    (void)name_.append("NVIDIA ");
    (void)name_.append(chip.row.code_name);
    (void)name_.append(chip.rankine ? " (Rankine)" : " (Curie)");
    status_.clear();
    (void)status_.append("identified: ");
    (void)status_.append_uint(device_.memory().vram_bytes >> 20);
    (void)status_.append(" MiB ");
    (void)status_.append(nv30_ram_type_name(device_.memory().type));
    (void)status_.append(device_.posted_by_driver() ? ", posted by the driver" : ", posted by the firmware");
    (void)status_.append(device_.interrupts() && device_.interrupts()->message_signalled() ? ", MSI" : ", polled");
  }

  void release_pci() {
    if (command_saved_ && context_.services.pci) {
      // Memory decoding and bus mastering as they were; the status half written as 0 (write-one-to-clear).
      context_.services.pci->write32(context_.pci_device.address, kPciCommand, command_);
    }
    command_saved_ = false;
  }

  void tear_down() {
    shaders_.reset();
    device_.stop();
    msi_.reset();
    release_pci();
    suspended_ = false;
  }

  driver::DriverBindContext context_;
  Nv30Device device_;
  driver::MmioRegisterSpace bar0_storage_, bar1_storage_, bar2_storage_;
  Optional<Nv30PciMsi> msi_;
  Optional<Nv30ShaderBackend> shaders_;
  uint16_t command_ = 0;
  bool command_saved_ = false;
  bool suspended_ = false;
  FixedString<64> name_{"NVIDIA NV30/NV40 family"};
  FixedString<160> status_;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || !context.is_pci()) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<Nv30Instance>(*services.allocator, context);
}

// One pattern per device id of the PciIds companion (Nv30Tables.generated.hpp).
struct Nv30Matches {
  driver::PciMatch entries[kNv30PciIdCount];
  constexpr Nv30Matches() : entries{} {
    for (uint32_t i = 0; i < kNv30PciIdCount; ++i) {
      entries[i].vendor = kNv30PciVendorNvidia;
      entries[i].device = kNv30PciIds[i].device;
      entries[i].device_mask = 0xffff;
      entries[i].class_code = kPciClassDisplay;
      entries[i].subclass = 0xff;
    }
  }
};
constexpr Nv30Matches kMatches{};

}  // namespace

void register_nv30(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv30-nv40";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kNv30PciIdCount);
  description.create = &create;
  description.priority = 1;   // over a generic NVIDIA probe for the same ids
  (void)registry.add(description);
}

}  // namespace hardware::nv_nv30
