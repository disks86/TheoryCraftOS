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

// register_nv50(): the NV50 family as a driver unit (docs/Hardware/Nvidia/NV50Tesla.md section 4, PciIds companion). The description
// matches vendor 0x10de, class 0x03 and the sixteen envytools device id ranges of the family (every id of the PciIds table lies in
// one); the identification of 1.2 then refuses anything BOOT_0 does not name as a chip of table 1.1.
//
// The instance: the BAR walk of section 4 (BAR0, BAR1, BAR3 with their sizes), memory decoding and bus mastering, BAR0 through
// driver_register_space(), the PRAMIN window and the BAR3 aperture mapped on first use through DriverServices::registers, the device
// (Nv50Device: 7.1), then the interrupt: MSI where section 4 allows it and the platform hands out a message line, else polling. It
// offers a probe (identification, VRAM size and the PTHERM temperature) and, once the display runs (J1), its display device.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pci.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

namespace {

// An MMIO window as bytes: the one place a mapped BAR becomes a pointer. Safe because the window stays mapped (uncached) until the
// instance stops, the view is exactly as long as the mapping, and nothing reads it after stop().
ByteView mapped_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}

// The PRAMIN window (BAR0 + 0x700000), the BAR3 aperture and the BAR1 aperture, mapped when the instance memory or the display first asks
// for them (BAR1 once: the display's scanout is drawn through it, 12).
class Nv50MappedWindows final : public INv50VramWindows {
 public:
  Nv50MappedWindows(IRegisterMapper* mapper, uint64_t bar0, uint64_t bar1, uint64_t bar1_bytes, uint64_t bar3, uint64_t bar3_bytes)
      : mapper_(mapper), bar0_(bar0), bar1_(bar1), bar1_bytes_(bar1_bytes), bar3_(bar3), bar3_bytes_(bar3_bytes) {}
  ByteView pramin() override { return map(bar0_ + kPraminWindow, kPraminWindowBytes); }
  ByteView bar3() override { return map(bar3_, bar3_bytes_); }
  ByteView bar1() override {
    if (bar1_view_.empty()) bar1_view_ = map(bar1_, bar1_bytes_);
    return bar1_view_;
  }

 private:
  ByteView map(uint64_t physical, uint64_t bytes) {
    MmioRegion region;
    if (mapper_ == nullptr || bytes == 0 || !mapper_->map_registers(physical, bytes, &region) || region.length() < bytes) [[unlikely]] {
      return ByteView();
    }
    return mapped_bytes(region).first(bytes);
  }
  IRegisterMapper* mapper_;
  uint64_t bar0_, bar1_, bar1_bytes_, bar3_, bar3_bytes_;
  ByteView bar1_view_;
};

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

class Nv50Instance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit Nv50Instance(const driver::DriverBindContext& context) : context_(context) {}
  ~Nv50Instance() { stop(); }
  Nv50Instance(const Nv50Instance&) = delete;
  Nv50Instance& operator=(const Nv50Instance&) = delete;

  // IDriverInstance and IGpuProbe share name() and status().
  const char* name() const override { return name_; }
  const char* status() const override { return device_ ? device_->status() : status_; }

  bool start() override {
    if (device_) return device_->running();
    return bring_up();
  }
  void stop() override { tear_down(); }
  bool suspend() override {
    // 15.5: the device keeps its channels across the sleep (Nv50Device::suspend saves the instance heap), then the PCI side: the
    // configuration header saved, the function disabled and in D3hot. A device that cannot be suspended that way (not running, no
    // memory for the copy) is stopped and started again on resume.
    // The devinit state does not survive the sleep (VideoBios resume rule): resume runs the init scripts again where it says so.
    repost_ = nv_vbios::resume_action(chipset_, nv_vbios::NvVbiosSleep::Suspend) == nv_vbios::NvVbiosResumeAction::Post;
#if defined(NV50_GRAPHICS_DEVICE)
    // The images live in VRAM, which the sleep does not keep: copied out first (a device that cannot copy them loses its 3D device).
    if (graphics_ && !graphics_->suspend()) [[unlikely]] graphics_.reset();
#endif
    if (device_ && device_->running() && device_->suspend()) {
      const uint16_t pm = context_.services.pci != nullptr
                              ? context_.services.pci->find_capability(context_.pci_device.address, kPciCapPowerManagement)
                              : 0;
      if (!nv50_pci_suspend(config_, *context_.services.time, pm, &pci_saved_)) [[unlikely]] {
        // The function stopped answering: nothing to resume.
        tear_down();
        status_ = "suspended (device lost)";
        return true;
      }
      return true;
    }
    tear_down();
    status_ = "suspended";
    return true;
  }
  bool resume() override {
    if (device_ && device_->suspended()) {
      Nv50DeviceConfig config = device_config_;
      config.force_post = repost_;
      if (nv50_pci_resume(config_, *context_.services.time, pci_saved_) && device_->resume(config)) {
        repost_ = false;
        // The message was lost with the function's state: program it again before arming.
        INv50MessageTarget* messages = nullptr;
        if (msi_.has_value() && msi_.value().program_message(vector_)) messages = &msi_.value();
        if (device_->enable_interrupts(messages)) {
#if defined(NV50_GRAPHICS_DEVICE)
          if (graphics_ && !graphics_->resume()) [[unlikely]] graphics_.reset();
#endif
          return true;
        }
      }
      // Whatever failed, start from scratch.
      tear_down();
    }
    if (device_) return device_->running();
    const bool ok = bring_up();
    if (ok) repost_ = false;
    return ok;
  }
  IGpuProbe* probe() override { return device_ && !device_->suspended() ? this : nullptr; }
  // Section 12: the display device while the display runs (null without one, or while suspended).
  IGraphicsProcessingUnit* display() override { return device_ && !device_->suspended() ? device_->display_device() : nullptr; }
#if defined(NV50_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override {
    return graphics_ && graphics_->ready() && device_ && !device_->suspended() ? graphics_.get() : nullptr;
  }
#endif

  // IGpuProbe: the device is already running when the pool asks.
  uint64_t vram_bytes() const override { return device_ ? device_->fb().vram.size : 0; }
  // -1 without a usable sensor (G80 without VBIOS calibration, G84+ without fuse 0x1a8 = 1: 15.4).
  int32_t temperature_millicelsius() override {
    int32_t celsius = 0;
    if (!device_ || device_->temperature(&celsius) != Nv50ThermStatus::Ok) return -1;
    return celsius > INT32_MAX / 1000 ? INT32_MAX : celsius * 1000;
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
    config_ = Nv50PciConfig(*services.pci, context_.pci_device.address);
    Nv50PciBars bars;
    const Nv50PciStatus found = nv50_pci_find_bars(config_, &bars);
    if (found != Nv50PciStatus::Ok) [[unlikely]] return refuse(nv50_pci_status_name(found));
    if (!nv50_pci_enable(config_, &command_)) [[unlikely]] return refuse("pci: memory decoding or bus mastering stays off");
    command_saved_ = true;
    driver::IRegisterSpace* bar0 = driver::driver_register_space(services, bars.bar0.base, kNv50Bar0Bytes, bar0_storage_);
    if (bar0 == nullptr) [[unlikely]] return refuse("pci: BAR0 not mapped");
    windows_.emplace(services.registers, bars.bar0.base, bars.bar1.base, bars.bar1.bytes, bars.bar3.base, bars.bar3.bytes);
    device_ = UniquePointer<Nv50Device>::make(*services.allocator, *services.allocator, *bar0, *services.time, windows_.value());
    if (!device_) [[unlikely]] return refuse("out of memory");
    Nv50DeviceConfig config;
    config.pci_device_id = context_.pci_device.device_id;
    config.bar1_bytes = bars.bar1.bytes;
    config.bar3_bytes = bars.bar3.bytes;
    config.cpu_big_endian = kBigEndianHost;
    const uint32_t subsystem = static_cast<uint32_t>(config_.read(0x2c, 4));
    config.subsystem_vendor = static_cast<uint16_t>(subsystem);
    config.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
    config.force_post = repost_;
    // The video falcons read their images from the system's firmware folder (8.2); SEC and CE need nvkm's microcode, which no
    // source here has (status file, gap list): they stay in reset.
    config.falcons.source = context_.services.firmware;
    // Section 12: the display through the DisplayEvo unit, taking over what the VBIOS lit.
    config.display = true;
    device_config_ = config;
    if (!device_->start(config)) [[unlikely]] {
      // Keep the device's own text (static) for status() after the device is gone.
      const char* text = device_->status();
      return refuse(text);
    }
    chipset_ = device_->chip().chipset;
    const Nv50Row* row = device_->chip().row;
    name_ = row != nullptr ? row->code_name : "NV50";
    if (!device_->enable_interrupts(attach_messages())) [[unlikely]] {
      // (a scheduler that cannot start the deferred-work or the poll thread: nothing would service the device)
      const char* text = device_->status();
      return refuse(text);
    }
    start_graphics();
    return true;
  }

  // The 3D device (G4) on the running device; the driver runs without it when it cannot start (out of memory, a hung PGRAPH).
  void start_graphics() {
#if defined(NV50_GRAPHICS_DEVICE)
    // VRAM for its images: above the boot framebuffer that the firmware's display still scans out (its size is not known here: the first
    // 64 MiB, a quarter of a smaller board, are left to it; status file R9), up to the instance heap.
    const nv_memfifo::NvMemFifoVram& vram = device_->fb().vram;
    if (vram.heap_count == 0 || device_->instmem() == nullptr) [[unlikely]] return;
    const uint64_t kReserve = uint64_t{64} << 20;
    uint64_t start = vram.size / 4 < kReserve ? vram.size / 4 : kReserve;
    start = start < vram.heaps[0].start ? vram.heaps[0].start : start;
    start = (start + 0xffff) & ~uint64_t{0xffff};
    const uint64_t end = device_->instmem()->config().heap_address;
    if (end <= start || end - start < (uint64_t{16} << 20)) [[unlikely]] return;
    Nv50GdConfig config;
    config.vram_start = start;
    config.vram_bytes = (end - start) & ~uint64_t{0xffff};
    graphics_ = UniquePointer<Nv50GraphicsDevice>::make(*context_.services.allocator, *context_.services.allocator, *device_,
                                                        *context_.services.time, config);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_.reset();
#endif
  }

  // Section 4: MSI unless the chip, the board or the host forbids it, and only with a message line and a working capability; the line is
  // attached before the message is programmed, so that nothing the device sends is lost.
  INv50MessageTarget* attach_messages() {
    const driver::DriverServices& services = context_.services;
    if (services.interrupts == nullptr || !nv50_msi_allowed(device_->chip(), context_.pci_device.device_id, kBigEndianHost)) return nullptr;
    const Optional<driver::IInterruptLines::MessageLine> line = services.interrupts->allocate_message_line();
    if (!line.has_value()) return nullptr;
    if (!services.interrupts->attach(line.value().number, false, true, &Nv50Device::interrupt_entry, device_.get(), "nv50")) return nullptr;
    line_ = line.value().number;
    vector_ = line.value().vector;
    attached_ = true;
    msi_.emplace(*services.pci, context_.pci_device.address, kernel::core_hardware_id(0));
    if (!msi_.value().program_message(line.value().vector)) {
      msi_.reset();
      services.interrupts->detach(line_, &Nv50Device::interrupt_entry, device_.get());
      attached_ = false;
      return nullptr;
    }
    return &msi_.value();
  }

  void tear_down() {
#if defined(NV50_GRAPHICS_DEVICE)
    graphics_.reset();   // (its channel and memory go while the device still runs)
#endif
    if (device_) device_->stop();
    if (attached_) {
      context_.services.interrupts->detach(line_, &Nv50Device::interrupt_entry, device_.get());
      attached_ = false;
    }
    msi_.reset();
    device_.reset();
    windows_.reset();
    if (command_saved_) nv50_pci_restore(config_, command_);
    command_saved_ = false;
  }

  using Nv50Row = Nv50ChipRow;
  driver::DriverBindContext context_;
  Nv50PciConfig config_;
  uint16_t command_ = 0;
  bool command_saved_ = false;
  driver::MmioRegisterSpace bar0_storage_;
  Optional<Nv50MappedWindows> windows_;
  UniquePointer<Nv50Device> device_;
#if defined(NV50_GRAPHICS_DEVICE)
  UniquePointer<Nv50GraphicsDevice> graphics_;   // (declared after the device it uses)
#endif
  Optional<Nv50PciMsi> msi_;
  uint32_t line_ = 0;
  uint32_t vector_ = 0;
  bool attached_ = false;
  Nv50DeviceConfig device_config_;   // the configuration of the last start, for resume
  Nv50PciSaved pci_saved_;           // the PCI header across a suspend (15.5 step 5)
  uint16_t chipset_ = 0;     // of the last start, for the resume rule
  bool repost_ = false;      // the next start runs the VBIOS scripts again (after a suspend)
  const char* name_ = "NVIDIA NV50 family";
  const char* status_ = "not started";
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || !context.is_pci()) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<Nv50Instance>(*services.allocator, context);
}

// One pattern per envytools range of NV50Tesla.PciIds.md: each range is a power-of-two block aligned to its size, so it is one mask.
struct Nv50Matches {
  driver::PciMatch entries[kNv50PciRangeCount];
  constexpr Nv50Matches() : entries{} {
    for (uint32_t i = 0; i < kNv50PciRangeCount; ++i) {
      const Nv50PciRange& range = kNv50PciRanges[i];
      const uint16_t span = static_cast<uint16_t>(range.last - range.first);
      entries[i].vendor = kNvidiaVendor;
      entries[i].device = range.first;
      entries[i].device_mask = static_cast<uint16_t>(~span);
      entries[i].class_code = 0x03;
      entries[i].subclass = 0xff;
    }
  }
};
constexpr bool ranges_are_masks() {
  for (const Nv50PciRange& range : kNv50PciRanges) {
    const uint32_t span = static_cast<uint32_t>(range.last - range.first) + 1;
    if ((span & (span - 1)) != 0 || (range.first & (span - 1)) != 0) return false;
  }
  return true;
}
static_assert(ranges_are_masks(), "every PCI id range of the family must be one aligned power-of-two block");
constexpr Nv50Matches kMatches{};

}  // namespace

void register_nv50(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv50-tesla";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kNv50PciRangeCount);
  description.create = &create;
  description.priority = 1;   // over a generic NVIDIA probe for the same ids
  (void)registry.add(description);
}

}  // namespace hardware::nv_nv50
