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

// The Vc4Display unit's entries in the driver registry (docs/Hardware/DriverArchitecture.md 3.14).
//
// The devicetree describes the display as many nodes: the top-level DRM node (`brcm,bcm2835-vc4`, `brcm,cygnus-vc4`, `brcm,bcm2711-vc5`,
// `brcm,bcm2712-vc6`), the HVS, one node per pixel valve, per HDMI controller, the VEC, and on BCM2711/2712 the `brcm,l2-intc` controllers. The unit
// matches only the top node and runs them as one device: its instance looks the other nodes up on DriverServices::platform by compatible (section 1 of
// the hardware document), maps every window through driver_register_space(), and builds the native backend and the display device over them. The block
// nodes are not matched at all, so the host binds nothing else to them.
//
// The firmware-driven display ("firmware KMS", Vc4Display.FirmwareKms.md) has its own node (`raspberrypi,rpi-firmware-kms`, `-2711`, `-2712`), and a
// devicetree that enables it hands the display to the firmware: the top node's instance then starts as a light instance that touches nothing
// ("display left to the firmware"), and the firmware node's instance drives the display through the mailbox.
//
// Both reach the firmware through the `brcm,bcm2835-mbox` node's registers (RegisterMailboxPort) with a property buffer in DMA memory.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFkmsOutputs.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayNative.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegistration.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::vc4_display {

namespace {

constexpr StringView kTopCompatible[] = {"brcm,bcm2835-vc4", "brcm,cygnus-vc4", "brcm,bcm2711-vc5", "brcm,bcm2712-vc6"};
constexpr StringView kFkmsCompatible[] = {"raspberrypi,rpi-firmware-kms", "raspberrypi,rpi-firmware-kms-2711", "raspberrypi,rpi-firmware-kms-2712"};
constexpr StringView kMailboxCompatible = "brcm,bcm2835-mbox";
constexpr StringView kL2IntcCompatible = "brcm,l2-intc";
constexpr StringView kSocCompatible[] = {"brcm,bcm2835", "brcm,bcm2836", "brcm,bcm2837", "brcm,bcm2711", "brcm,bcm2712"};
constexpr uint64_t kMailboxWindowBytes = 0x40;
constexpr uint64_t kSmiWindowBytes = 0x20;   // SMICS 0x00 to SMIDSW1 0x1c

// The `brcm,l2-intc` controllers are told apart by where they sit (section 4 table): the low 28 bits of the CPU address are the bus offset inside the
// peripheral window on every chip (0x7ef00100 seen at 0xfef00100 on BCM2711; 0x10_7d510600 and 0x10_7c502000 on BCM2712).
constexpr uint64_t kPeripheralOffsetMask = 0x0fffffff;
constexpr uint64_t kAonIntrBcm2711 = 0x0ef00100, kAonIntrBcm2712 = 0x0d510600, kDispIntrBcm2712 = 0x0c502000;

bool enabled_compatible_exists(const driver::IPlatformBus& bus, ArrayView<const StringView> compatibles) {
  for (const StringView& compatible : compatibles)
    for (uint32_t nth = 0;; ++nth) {
      const driver::PlatformDevice* node = bus.find_compatible(compatible, nth);
      if (!node) break;
      if (node->enabled) return true;
    }
  return false;
}

const driver::PlatformDevice* first_enabled(const driver::IPlatformBus& bus, StringView compatible) {
  for (uint32_t nth = 0;; ++nth) {
    const driver::PlatformDevice* node = bus.find_compatible(compatible, nth);
    if (!node) return nullptr;
    if (node->enabled) return node;
  }
}

Optional<TopNode> top_node_of(const driver::PlatformDevice& node) {
  for (uint32_t i = 0; i < node.compatible_count; ++i) {
    const Optional<TopNode> top = top_node_from_compatible(node.compatible[i].view());
    if (top) return top;
  }
  return {};
}

LineSetup line_of(const driver::PlatformDevice& node) {
  LineSetup line;
  if (node.interrupt_count == 0) return line;
  line.present = true;
  line.number = node.interrupts[0].number;
  line.level = node.interrupts[0].level;
  line.active_high = node.interrupts[0].active_high;
  return line;
}

// The mailbox to the VideoCore firmware: the `brcm,bcm2835-mbox` registers and a property buffer the firmware can reach.
class MailboxLink {
 public:
  // False when there is no enabled mailbox node, its window cannot be had, or no buffer the firmware reaches could be allocated.
  [[nodiscard]] bool open(const driver::DriverServices& services, const ChipInfo& chip) {
    const driver::PlatformDevice* node = first_enabled(*services.platform, kMailboxCompatible);
    if (!node || node->range_count == 0 || node->ranges[0].bytes < kMailboxWindowBytes) return false;
    driver::IRegisterSpace* regs = driver::driver_register_space(services, node->ranges[0].base, node->ranges[0].bytes, storage_);
    if (!regs) [[unlikely]] return false;
    if (!memory_.allocate(*services.allocator, chip)) [[unlikely]] return false;
    port_ = UniquePointer<RegisterMailboxPort>::make(*services.allocator, *regs, *services.time);
    mailbox_ = port_ ? UniquePointer<VcMailbox>::make(*services.allocator, *port_, memory_) : UniquePointer<VcMailbox>();
    if (!mailbox_) [[unlikely]] {
      close();
      return false;
    }
    return true;
  }
  void close() {
    mailbox_ = UniquePointer<VcMailbox>();
    port_ = UniquePointer<RegisterMailboxPort>();
    memory_.release();
  }
  VcMailbox* mailbox() { return mailbox_.get(); }

 private:
  driver::MmioRegisterSpace storage_;
  UniquePointer<RegisterMailboxPort> port_;
  DmaMessageMemory memory_;
  UniquePointer<VcMailbox> mailbox_;
};

// The instance of the top-level DRM node: the native pipeline.
class NativeInstance final : public driver::IDriverInstance {
 public:
  explicit NativeInstance(const driver::DriverBindContext& context) : services_(context.services), node_(*context.platform_device) {}
  ~NativeInstance() { stop(); }

  const char* name() const override { return "Broadcom VC4 display"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (enabled_compatible_exists(*services_.platform, ArrayView<const StringView>(kFkmsCompatible, 3))) {
      // The devicetree gives the display to the firmware (section 1 of Vc4Display.FirmwareKms.md): touch nothing.
      (void)status_.assign("display left to the firmware (firmware KMS node enabled)");
      started_ = true;
      light_ = true;
      return true;
    }
    if (!bring_up()) [[unlikely]] {
      release();
      return false;
    }
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
    release();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_ || light_) return true;
    const bool done = device_->suspend();
    (void)status_.assign(done ? "suspended" : "running: suspend failed");
    return done;
  }
  bool resume() override {
    if (!started_ || light_) return true;
    if (!device_->resume()) [[unlikely]] {
      (void)status_.assign("resume failed: ");
      (void)status_.append(device_->backend_error());
      return false;
    }
    (void)status_.assign("running: resumed");
    return true;
  }

  IGraphicsProcessingUnit* display() override { return started_ && !light_ ? device_.get() : nullptr; }

 private:
  bool fail(const char* why, const char* detail = nullptr) {
    (void)status_.assign(why);
    if (detail) {
      (void)status_.append(": ");
      (void)status_.append(detail);
    }
    return false;
  }

  void release() {
    device_ = UniquePointer<Vc4DisplayDevice>();   // (its destructor turns the outputs off)
    backend_ = UniquePointer<NativeOutputs>();
    mailbox_.close();
    light_ = false;
  }

  driver::IRegisterSpace* map(const driver::PlatformRange& range, uint32_t& slot) {
    if (slot >= kWindows) [[unlikely]] return nullptr;
    return driver::driver_register_space(services_, range.base, range.bytes, storage_[slot++]);
  }

  [[nodiscard]] bool bring_up() {
    const driver::IPlatformBus& bus = *services_.platform;
    allocators::IAllocator& allocator = *services_.allocator;
    // Section 1: the generation from the top node, the chip from the SoC (GEN4) or the HVS version (GEN6).
    const Optional<TopNode> found_top = top_node_of(node_);
    if (!found_top) [[unlikely]] return fail("unknown display node");
    const TopNode top = *found_top;
    if (!top.has_display) [[unlikely]] return fail("no display output on this chip (Cygnus)");
    Chip chip = top.chip;
    if (top.generation == Generation::Gen4) {
      // The BCM2835 differs only in its DMA alias; an AArch64 kernel runs on the BCM2837 (and BCM2836 r1.2), which is the default.
      for (const StringView& soc : kSocCompatible) {
        if (!bus.find_compatible(soc)) continue;
        const Optional<Chip> found = chip_from_soc_compatible(soc);
        if (found) chip = *found;
        break;
      }
    }
    static constexpr StringView kHvs[3] = {"brcm,bcm2835-hvs", "brcm,bcm2711-hvs", "brcm,bcm2712-hvs"};
    const driver::PlatformDevice* hvs_node = first_enabled(bus, kHvs[static_cast<uint32_t>(top.generation)]);
    if (!hvs_node || hvs_node->range_count == 0) [[unlikely]] return fail("no HVS node");
    uint32_t slot = 0;
    driver::IRegisterSpace* hvs = map(hvs_node->ranges[0], slot);
    if (!hvs) [[unlikely]] return fail("HVS registers could not be mapped");
    if (top.generation == Generation::Gen6) {
      if (hvs->length() < 4) [[unlikely]] return fail("HVS window too small");
      chip = stepping_from_version(read_stepping(*hvs));   // 7.3 step 1
    }
    const ChipInfo& info = chip_info(chip);

    // The firmware (section 8): without it the handover message is not sent and the core clock maximum is unknown (HDMI stays at 340 MHz).
    const bool have_mailbox = mailbox_.open(services_, info);

    NativeSetup setup;
    setup.allocator = &allocator;
    setup.time = services_.time;
    setup.interrupts = services_.interrupts;
    setup.resources = services_.resources;
    setup.chip = &info;
    setup.dma = info.dma;
    setup.mailbox = have_mailbox ? mailbox_.mailbox() : nullptr;
    setup.hvs = hvs;
    setup.hvs_device = hvs_node;
    setup.hvs_line = line_of(*hvs_node);
    for (uint32_t p = 0; p < info.pixel_valve_count; ++p) {
      const PixelValveInfo& pv = info.pixel_valves[p];
      const driver::PlatformDevice* node = first_enabled(bus, pv.compatible);
      if (!node || node->range_count == 0) continue;
      NativeSetup::PixelValveSetup& out = setup.pixel_valves[setup.pixel_valve_count];
      out.regs = map(node->ranges[0], slot);
      if (!out.regs) [[unlikely]] return fail("pixel valve registers could not be mapped");
      out.info = &pv;
      out.line = line_of(*node);
      ++setup.pixel_valve_count;
    }
    if (setup.pixel_valve_count == 0) [[unlikely]] return fail("no pixel valve node");
    for (uint8_t port = 0; port < info.hdmi_count && port < 2; ++port) {
      static constexpr StringView kHdmi[3][2] = {{"brcm,bcm2835-hdmi", ""}, {"brcm,bcm2711-hdmi0", "brcm,bcm2711-hdmi1"}, {"brcm,bcm2712-hdmi0", "brcm,bcm2712-hdmi1"}};
      const driver::PlatformDevice* node = first_enabled(bus, kHdmi[static_cast<uint32_t>(info.generation)][port]);
      const Optional<HdmiVariant> variant = hdmi_variant(chip, port);
      if (!node || !variant) continue;
      NativeSetup::HdmiSetup& out = setup.hdmi[setup.hdmi_count];
      out.port = port;
      out.device = node;
      const uint32_t used = hdmi_blocks_used(*variant);
      for (uint32_t b = 1; b < reg::kHdmiBlockCount; ++b) {
        if (!(used & (1u << b))) continue;
        const HdmiBlock block = static_cast<HdmiBlock>(b);
        const driver::PlatformRange* range = node->range(hdmi_block_name(block));
        // BCM2835 trees may carry no reg-names: `hdmi` is the first range and `hd` the second (12.9).
        if (!range && *variant == HdmiVariant::Bcm2835 && node->range_count >= 2 && node->ranges[0].name.empty())
          range = &node->ranges[block == HdmiBlock::Hdmi ? 0 : 1];
        if (!range) continue;   // HdmiRegs::complete() refuses the port
        out.blocks[b] = map(*range, slot);
        if (!out.blocks[b]) [[unlikely]] return fail("HDMI registers could not be mapped");
      }
      ConstByteView property;
      out.wifi_coexistence = bus.property(*node, "wifi-2.4ghz-coexistence", &property);
      ++setup.hdmi_count;
    }
    if (info.generation != Generation::Gen6) {
      const driver::PlatformDevice* vec = first_enabled(bus, info.generation == Generation::Gen4 ? "brcm,bcm2835-vec" : "brcm,bcm2711-vec");
      if (vec && vec->range_count != 0) {
        setup.vec = map(vec->ranges[0], slot);
        if (!setup.vec) [[unlikely]] return fail("VEC registers could not be mapped");
        setup.vec_device = vec;
      }
    }
    for (uint32_t nth = 0;; ++nth) {
      const driver::PlatformDevice* node = bus.find_compatible(kL2IntcCompatible, nth);
      if (!node) break;
      if (!node->enabled || node->range_count == 0) continue;
      const uint64_t where = node->ranges[0].base & kPeripheralOffsetMask;
      const bool aon = (info.generation == Generation::Gen5 && where == kAonIntrBcm2711) || (info.generation == Generation::Gen6 && where == kAonIntrBcm2712);
      const bool disp = info.generation == Generation::Gen6 && where == kDispIntrBcm2712;
      if (!aon && !disp) continue;
      driver::IRegisterSpace* regs = map(node->ranges[0], slot);
      if (!regs) [[unlikely]] return fail("interrupt controller registers could not be mapped");
      if (aon) {
        setup.aon_intr = regs;
        setup.aon_line = line_of(*node);
      } else {
        setup.disp_intr = regs;
      }
    }

    backend_ = UniquePointer<NativeOutputs>::make(allocator, setup);
    if (!backend_) [[unlikely]] return fail("out of memory");
    const NativeStatus status = backend_->start();
    if (status != NativeStatus::Ok) [[unlikely]] {
      if (status == NativeStatus::HvsBringUp) return fail("HVS bring-up failed", hvs_status_name(backend_->hvs_status()));
      if (status == NativeStatus::HvsClock) return fail("HVS clock failed", driver::resource_status_name(backend_->clock_status()));
      return fail(native_status_name(status));
    }
    device_ = UniquePointer<Vc4DisplayDevice>::make(allocator, allocator, *backend_, *services_.time, "Broadcom VC4 display");
    if (!device_) [[unlikely]] return fail("out of memory");
    if (!device_->initialize()) [[unlikely]] {
      return fail(device_error_name(device_->last_error()), device_->last_error() == DeviceError::ModeRefused ? device_->backend_error() : nullptr);
    }
    status_.clear();
    (void)status_.append("running: native, ");
    (void)status_.append(info.name);
    (void)status_.append(", ");
    (void)status_.append_uint(backend_->output_count());
    (void)status_.append(backend_->output_count() == 1 ? " output, " : " outputs, ");
    (void)status_.append_uint(device_->active_outputs());
    (void)status_.append(" shown");
    (void)status_.append(backend_->polled_lines() == 0 ? ", interrupts" : backend_->attached_lines() == 0 ? ", polled" : ", some lines polled");
    if (!have_mailbox) (void)status_.append(", no firmware mailbox");
    else if (backend_->firmware_max_core_hz() == 0) (void)status_.append(", core clock maximum unknown");
    if (backend_->hvs_clock_assumed()) (void)status_.append(", HVS clock left to the firmware");
    if (backend_->handed_over()) (void)status_.append(", firmware output shut down");
    return true;
  }

  static constexpr uint32_t kWindows = 1 + kMaxPixelValves + 2 * reg::kHdmiBlockCount + 1 + 2;

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace storage_[kWindows];
  MailboxLink mailbox_;
  UniquePointer<NativeOutputs> backend_;        // (declared before the device, which uses it until it is gone)
  UniquePointer<Vc4DisplayDevice> device_;
  FixedString<160> status_;
  bool started_ = false;
  bool light_ = false;
};

// The instance of a firmware KMS node.
class FirmwareInstance final : public driver::IDriverInstance {
 public:
  explicit FirmwareInstance(const driver::DriverBindContext& context) : services_(context.services), node_(*context.platform_device) {}
  ~FirmwareInstance() { stop(); }

  const char* name() const override { return "Broadcom VC4 display (firmware)"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] {
      release();
      return false;
    }
    started_ = true;
    return true;
  }
  void stop() override {
    if (!started_) return;
    started_ = false;
    release();
    (void)status_.assign("stopped");
  }
  bool suspend() override {
    if (!started_) return true;
    const bool done = device_->suspend();
    (void)status_.assign(done ? "suspended" : "running: suspend failed");
    return done;
  }
  bool resume() override {
    if (!started_) return true;
    if (!device_->resume()) [[unlikely]] {
      (void)status_.assign("resume failed");
      return false;
    }
    (void)status_.assign("running: resumed");
    return true;
  }
  IGraphicsProcessingUnit* display() override { return started_ ? device_.get() : nullptr; }

 private:
  bool fail(const char* why, const char* detail = nullptr) {
    (void)status_.assign(why);
    if (detail) {
      (void)status_.append(": ");
      (void)status_.append(detail);
    }
    return false;
  }
  void release() {
    device_ = UniquePointer<Vc4DisplayDevice>();
    if (backend_) backend_->stop();
    backend_ = UniquePointer<FkmsOutputs>();
    mailbox_.close();
  }

  [[nodiscard]] bool bring_up() {
    allocators::IAllocator& allocator = *services_.allocator;
    // The chip by the node's compatible: the DMA window of the property buffer and the planes (section 4). The plain compatible is the BCM2835 family,
    // of which an AArch64 kernel runs on the BCM2837.
    Chip chip = Chip::Bcm2837;
    if (node_.is_compatible(kFkmsCompatible[1])) chip = Chip::Bcm2711;
    if (node_.is_compatible(kFkmsCompatible[2])) chip = Chip::Bcm2712C0;
    const ChipInfo& info = chip_info(chip);
    if (!mailbox_.open(services_, info)) [[unlikely]] return fail("no firmware mailbox");
    // The SMI doorbell window (BCM2835/6/7, BCM2711); the vblank doorbell is not used, but SMICS is cleared at start-up (section 5 step 1).
    driver::IRegisterSpace* smi = nullptr;
    if (chip != Chip::Bcm2712C0 && node_.range_count != 0 && node_.ranges[0].bytes >= kSmiWindowBytes)
      smi = driver::driver_register_space(services_, node_.ranges[0].base, node_.ranges[0].bytes, smi_storage_);
    backend_ = UniquePointer<FkmsOutputs>::make(allocator, *mailbox_.mailbox(), smi, info.dma);
    if (!backend_) [[unlikely]] return fail("out of memory");
    const FkmsStatus status = backend_->start();
    if (status != FkmsStatus::Ok) [[unlikely]] return fail("firmware display start-up failed", fkms_status_name(status));
    device_ = UniquePointer<Vc4DisplayDevice>::make(allocator, allocator, *backend_, *services_.time, "Broadcom VC4 display (firmware)");
    if (!device_) [[unlikely]] return fail("out of memory");
    if (!device_->initialize()) [[unlikely]]
      return fail(device_error_name(device_->last_error()), device_->last_error() == DeviceError::ModeRefused ? device_->backend_error() : nullptr);
    status_.clear();
    (void)status_.append("running: firmware, ");
    (void)status_.append_uint(backend_->output_count());
    (void)status_.append(backend_->output_count() == 1 ? " display, " : " displays, ");
    (void)status_.append_uint(device_->active_outputs());
    (void)status_.append(" shown");
    return true;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace smi_storage_;
  MailboxLink mailbox_;
  UniquePointer<FkmsOutputs> backend_;
  UniquePointer<Vc4DisplayDevice> device_;
  FixedString<160> status_;
  bool started_ = false;
};

bool services_usable(const driver::DriverBindContext& context) {
  const driver::DriverServices& s = context.services;
  return context.platform_device && s.allocator && s.time && s.platform;
}

UniquePointer<driver::IDriverInstance> create_native(const driver::DriverBindContext& context) {
  if (!services_usable(context)) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<NativeInstance>(*context.services.allocator, context);
}

UniquePointer<driver::IDriverInstance> create_firmware(const driver::DriverBindContext& context) {
  if (!services_usable(context)) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<FirmwareInstance>(*context.services.allocator, context);
}

}  // namespace

void register_vc4_display(driver::DriverRegistry& registry) {
  driver::DriverDescription native;
  native.name = "vc4-display";
  native.kind = driver::DriverKind::Display;
  native.compatible = ArrayView<const StringView>(kTopCompatible, 4);
  native.create = &create_native;
  (void)registry.add(native);

  driver::DriverDescription firmware;
  firmware.name = "vc4-firmware-kms";
  firmware.kind = driver::DriverKind::Display;
  firmware.compatible = ArrayView<const StringView>(kFkmsCompatible, 3);
  firmware.create = &create_firmware;
  (void)registry.add(firmware);
}

}  // namespace hardware::vc4_display
