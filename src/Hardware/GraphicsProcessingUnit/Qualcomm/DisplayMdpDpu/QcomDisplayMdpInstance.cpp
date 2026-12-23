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

// The driver instance of the MDP5 and MDP4 bindings (docs/Hardware/Qualcomm/DisplayMdpDpu.md 1.1, 4.1 .. 4.3, 7.1, 7.3, 7.4, 7.8, 14.1,
// 14.3): one display device showing one HDMI monitor through the core's display path.
//
// MDP5 (MSM8x74, APQ8084, MSM8x94, MSM8x16 and the other rows of the Mdp5Catalog companion): the instance binds to the MDSS wrapper node
// (`qcom,mdss`) and finds on DriverServices::platform
//   - the MDP5 node (`qcom,mdp5`, or `qcom,<soc>-mdp5`) whose `mdp_phys` region lies within the wrapper's 1 MiB (4.1: MSM8974 at
//     MDSS + 0x100);
//   - the HDMI transmitter whose `core_physical` region lies there too, and its PHY (HdmiConnector).
// It powers the wrapper (7.1: GDSC, clocks, interconnect; no UBWC before MDSS 4.0), brings MDP5 up (7.3: the configuration by the
// MDP_HW_VERSION minor) and attaches the wrapper's line: its chained dispatch (14.1) hands the MDP child (bit 0) to the path's interrupt
// part and the HDMI child (bit 8) to the transmitter.
// MDP4 (MSM8x60, MSM8960, APQ8064): the instance binds to the MDP4 node (`qcom,mdp4`, no wrapper), brings it up (7.4, with the core clock
// limit of the board's SoC, 4.3) and attaches its line to the path's interrupt part; the HDMI transmitter (`qcom,hdmi-tx-8660` /
// `-8960`) has a line of its own.
//
// DSI panels and the MDP4 LVDS panel are not driven (they need panel drivers, status file N10), so a board whose only output is a panel
// is refused with that reason. Without interrupt delivery every wait polls (DriverArchitecture.md 3.11).
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdpInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiConnector.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInstanceSupport.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Scanout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5Scanout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdssPower.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::qcom_display {

namespace {

constexpr StringView kMdp4Compatible = "qcom,mdp4", kMdp5Compatible = "qcom,mdp5", kMdp5Suffix = "-mdp5";
constexpr uint64_t kMdssWindow = 0x100000;            // the wrapper's register block: its children lie within it (4.1)
constexpr uint32_t kFirstSharedInterrupt = 32;        // GIC: a smaller number on a child node is an MDSS child bit
constexpr uint32_t kMdssChildHdmi = static_cast<uint32_t>(MdssChild::Hdmi);

struct SocClock {
  StringView soc;
  uint64_t hz;
};
// 4.3: the board values (`mdp_max_clk`), which a driver should use.
constexpr SocClock kMdp4BoardClocks[] = {{"apq8064", 266'666'667}, {"msm8960", 200'000'000}, {"msm8930", 200'000'000}, {"msm8660", 200'000'000}};

const driver::PlatformRange* first_range(const driver::PlatformDevice& node, StringView a, StringView b = StringView()) {
  if (const driver::PlatformRange* r = node.range(a)) return r;
  if (!b.empty())
    if (const driver::PlatformRange* r = node.range(b)) return r;
  return node.range_count != 0 ? &node.ranges[0] : nullptr;
}

bool within(uint64_t base, uint64_t window_base) { return base >= window_base && base - window_base < kMdssWindow; }

bool is_mdp5(const driver::PlatformDevice& node) {
  for (uint32_t c = 0; c < node.compatible_count; ++c) {
    const StringView compatible = node.compatible[c].view();
    if (compatible.equals(kMdp5Compatible) || (compatible.starts_with("qcom,") && compatible.ends_with(kMdp5Suffix))) return true;
  }
  return false;
}

const driver::PlatformDevice* find_mdp5(const driver::IPlatformBus& bus, uint64_t mdss_base) {
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !node->enabled || !is_mdp5(*node)) continue;
    const driver::PlatformRange* mdp = first_range(*node, "mdp_phys");
    if (mdp && within(mdp->base, mdss_base)) return node;
  }
  return nullptr;
}

// The HDMI transmitter: within the wrapper's block on MDP5 (`window` true), the first enabled one on an MDP4 board (no wrapper).
const driver::PlatformDevice* find_hdmi(const driver::IPlatformBus& bus, bool window, uint64_t mdss_base) {
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !node->enabled || !is_hdmi_transmitter(*node)) continue;
    const driver::PlatformRange* core = hdmi_core_range(*node);
    if (!core) continue;
    if (!window || within(core->base, mdss_base)) return node;
  }
  return nullptr;
}

const char* mdp5_error_name(Mdp5Error error) {
  switch (error) {
    case Mdp5Error::None: return "none";
    case Mdp5Error::BadArgument: return "bad argument";
    case Mdp5Error::NotPresent: return "block not present";
    case Mdp5Error::NoSpace: return "SMP pool full";
    case Mdp5Error::Timeout: return "CTL flush timed out";
    case Mdp5Error::DeviceGone: return "registers read all ones";
    case Mdp5Error::WrongVersion: return "MDP_HW_VERSION not in the MDP5 catalog";
    case Mdp5Error::Clock: return "MDP5 clocks";
    case Mdp5Error::Iommu: return "IOMMU";
    case Mdp5Error::NotRunning: return "not running";
  }
  return "unknown";
}

const char* mdp4_error_name(Mdp4Error error) {
  switch (error) {
    case Mdp4Error::None: return "none";
    case Mdp4Error::BadArgument: return "bad argument";
    case Mdp4Error::Unsupported: return "unsupported";
    case Mdp4Error::Timeout: return "timed out";
    case Mdp4Error::DeviceGone: return "registers read all ones";
    case Mdp4Error::WrongVersion: return "VERSION is not MDP4 revision 0 to 2";
    case Mdp4Error::Clock: return "MDP4 clocks";
    case Mdp4Error::Iommu: return "IOMMU";
    case Mdp4Error::NotRunning: return "not running";
  }
  return "unknown";
}

class QcomDisplayMdpInstance final : public driver::IDriverInstance {
 public:
  explicit QcomDisplayMdpInstance(const driver::DriverBindContext& context)
      : services_(context.services), node_(*context.platform_device), mdp4_(context.platform_device->is_compatible(kMdp4Compatible)) {
    (void)status_.assign("not started");
  }
  ~QcomDisplayMdpInstance() { release(); }

  const char* name() const override { return mdp4_ ? "Qualcomm MDP4 display" : "Qualcomm MDP5 display"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!(mdp4_ ? bring_up_mdp4() : bring_up_mdp5()) || !start_device()) [[unlikely]] {
      release();
      return false;
    }
    started_ = true;
    (void)status_.assign(device_->showing() ? "running" : "running: no monitor");
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
    release();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_ || suspended_) return true;
    (void)device_->suspend();
    // The interrupt routines leave the registers alone while the clocks are off (and none is still inside when they go off).
    gate_.close(*services_.time);
    if (mdp4_) {
      mdp4_core_->suspend();
    } else {
      mdp5_core_->suspend();
      (void)mdss_power_->power_down();
    }
    suspended_ = true;
    (void)status_.assign("suspended");
    return true;
  }

  bool resume() override {
    if (!started_ || !suspended_) return true;
    if (mdp4_) {
      if (const Mdp4Error e = mdp4_core_->resume(); e != Mdp4Error::None) [[unlikely]] return fail_status("resume: MDP4", mdp4_error_name(e));
    } else {
      if (!mdss_power_->power_up().ok()) [[unlikely]] return fail_status("resume: MDSS power");
      if (const Mdp5Error e = mdp5_core_->resume(); e != Mdp5Error::None) [[unlikely]] return fail_status("resume: MDP5", mdp5_error_name(e));
    }
    suspended_ = false;
    gate_.open();
    if (!device_->resume()) [[unlikely]] return fail_status("resume: the display output did not come back");
    (void)status_.assign("running: resumed");
    return true;
  }

  IGraphicsProcessingUnit* display() override { return started_ ? device_.get() : nullptr; }

 private:
  bool fail_status(const char* why, const char* detail = nullptr) {
    (void)status_.assign(why);
    if (detail) {
      (void)status_.append(": ");
      (void)status_.append(detail);
    }
    return false;
  }

  // An output line of its own (a GIC SPI rather than an MDSS child bit) is attached to on_output_interrupt.
  bool attach_output_line(const driver::PlatformDevice& out_node) {
    if (!services_.interrupts || out_node.interrupt_count == 0 || out_node.interrupts[0].number < kFirstSharedInterrupt) return false;
    const driver::PlatformInterrupt& line = out_node.interrupts[0];
    out_irq_attached_ = services_.interrupts->attach(line.number, line.level, line.active_high, &QcomDisplayMdpInstance::on_output_interrupt,
                                                     this, "qcom-hdmi");
    out_irq_number_ = line.number;
    return out_irq_attached_;
  }

  [[nodiscard]] bool bring_up_mdp5() {
    const driver::IPlatformBus& bus = *services_.platform;
    driver::ITimeSource& time = *services_.time;
    driver::IResourceControl& resources = services_.resources ? *services_.resources : firmware_resources_;
    const driver::PlatformRange* mdss_range = first_range(node_, "mdss_phys", "mdss");
    if (!mdss_range) [[unlikely]] return fail_status("MDSS node without registers");
    const driver::PlatformDevice* mdp5_node = find_mdp5(bus, mdss_range->base);
    if (!mdp5_node) [[unlikely]] return fail_status("no MDP5 node in the MDSS");
    hdmi_node_ = find_hdmi(bus, true, mdss_range->base);
    if (!hdmi_node_) [[unlikely]] return fail_status("no HDMI transmitter (DSI panels are not driven: no panel drivers)");
    driver::IRegisterSpace* mdss = windows_.map(*mdss_range);
    driver::IRegisterSpace* mdp = windows_.map(*first_range(*mdp5_node, "mdp_phys"));
    if (!mdss || !mdp) [[unlikely]] return fail_status("display registers could not be mapped");

    // 7.1 (an MDP5-era wrapper has no UBWC), then 7.3.
    mdss_.emplace(*mdss);
    mdss_power_.emplace(resources, node_, *mdss_, UbwcConfig{ubwc::kNone, 0, false, false}, 0);
    if (!mdss_power_->power_up().ok()) [[unlikely]] return fail_status("MDSS power");
    mdp5_core_.emplace(*mdp, resources, *mdp5_node, time);
    if (const Mdp5Error e = mdp5_core_->bring_up(Mdp5Platform{}); e != Mdp5Error::None) [[unlikely]] {
      return fail_status("MDP5 bring-up failed", mdp5_error_name(e));
    }

    // 4.2 / 14.1: the wrapper's line, the HDMI transmitter on child bit 8 (or a line of its own).
    if (services_.interrupts && node_.interrupt_count != 0) {
      const driver::PlatformInterrupt& line = node_.interrupts[0];
      irq_attached_ = services_.interrupts->attach(line.number, line.level, line.active_high, &QcomDisplayMdpInstance::on_mdss_interrupt, this,
                                                   "qcom-mdss");
      irq_number_ = line.number;
    }
    const bool hdmi_on_mdss = hdmi_node_->interrupt_count == 0 || hdmi_node_->interrupts[0].number == kMdssChildHdmi;
    hdmi_routed_ = irq_attached_ && hdmi_on_mdss;
    const bool hdmi_delivered = hdmi_routed_ || attach_output_line(*hdmi_node_);
    mdp5_scanout_.emplace(*mdp, *mdp5_core_, time);
    scanout_ = mdp5_scanout_.get();
    if (const char* why = hdmi_.build(windows_, bus, *hdmi_node_, time, resources, hdmi_delivered); why != nullptr) [[unlikely]] {
      return fail_status(why);
    }
    return true;
  }

  [[nodiscard]] bool bring_up_mdp4() {
    const driver::IPlatformBus& bus = *services_.platform;
    driver::ITimeSource& time = *services_.time;
    driver::IResourceControl& resources = services_.resources ? *services_.resources : firmware_resources_;
    const driver::PlatformRange* mdp_range = first_range(node_, "mdp4_phys");
    if (!mdp_range) [[unlikely]] return fail_status("MDP4 node without registers");
    hdmi_node_ = find_hdmi(bus, false, 0);
    if (!hdmi_node_) [[unlikely]] return fail_status("no HDMI transmitter (DSI and LVDS panels are not driven: no panel drivers)");
    driver::IRegisterSpace* mdp = windows_.map(*mdp_range);
    if (!mdp) [[unlikely]] return fail_status("display registers could not be mapped");

    Mdp4Platform platform;
    platform.max_core_clk_hz = mdp4_board_core_clock(bus);
    mdp4_core_.emplace(*mdp, resources, node_, time);
    if (const Mdp4Error e = mdp4_core_->bring_up(platform); e != Mdp4Error::None) [[unlikely]] {
      return fail_status("MDP4 bring-up failed", mdp4_error_name(e));
    }
    if (services_.interrupts && node_.interrupt_count != 0) {
      const driver::PlatformInterrupt& line = node_.interrupts[0];
      irq_attached_ = services_.interrupts->attach(line.number, line.level, line.active_high, &QcomDisplayMdpInstance::on_mdp4_interrupt, this,
                                                   "qcom-mdp4");
      irq_number_ = line.number;
    }
    const bool hdmi_delivered = attach_output_line(*hdmi_node_);
    mdp4_scanout_.emplace(*mdp, *mdp4_core_, time, irq_attached_);
    scanout_ = mdp4_scanout_.get();
    if (const char* why = hdmi_.build(windows_, bus, *hdmi_node_, time, resources, hdmi_delivered); why != nullptr) [[unlikely]] {
      return fail_status(why);
    }
    return true;
  }

  [[nodiscard]] bool start_device() {
    HdmiOutput* output = hdmi_.output();
    if (!output || !scanout_) [[unlikely]] return fail_status("display path incomplete");
    device_ = UniquePointer<QcomDisplayDevice>::make(*services_.allocator, *services_.allocator, *output, *scanout_, *services_.time, 0,
                                                     "Qualcomm HDMI");
    if (!device_) [[unlikely]] return fail_status("out of memory");
    gate_.open();
    if (!device_->initialize()) [[unlikely]] {
      if (device_->last_error() == DeviceError::NotStarted) return fail_status("HDMI transmitter", device_->output_error_text());
      if (device_->last_error() == DeviceError::Scanout) return fail_status("display path", scanout_error_name(device_->scanout_error()));
      return fail_status("display", device_error_name(device_->last_error()));
    }
    return true;
  }

  // The MDSS line (fast routine: registers and atomics only).
  static bool on_mdss_interrupt(void* context) {
    QcomDisplayMdpInstance* self = static_cast<QcomDisplayMdpInstance*>(context);
    const RoutineGuard guard(self->gate_);
    if (!guard.entered()) return false;
    return self->mdss_->dispatch(&QcomDisplayMdpInstance::on_child, self) != 0;
  }
  static void on_child(void* context, MdssChild child) {
    QcomDisplayMdpInstance* self = static_cast<QcomDisplayMdpInstance*>(context);
    if (child == MdssChild::Mdp) {
      (void)self->mdp5_scanout_->handle_interrupt();
    } else if (child == MdssChild::Hdmi && self->hdmi_routed_) {
      (void)self->hdmi_.output()->handle_interrupt();
    }
  }
  static bool on_mdp4_interrupt(void* context) {
    QcomDisplayMdpInstance* self = static_cast<QcomDisplayMdpInstance*>(context);
    const RoutineGuard guard(self->gate_);
    if (!guard.entered()) return false;
    return self->mdp4_scanout_->handle_interrupt();
  }
  static bool on_output_interrupt(void* context) {
    QcomDisplayMdpInstance* self = static_cast<QcomDisplayMdpInstance*>(context);
    const RoutineGuard guard(self->gate_);
    if (!guard.entered()) return false;
    return self->hdmi_.output()->handle_interrupt();
  }

  void release() {
    // The interrupt routines first (detach returns once no core is inside them), then everything in reverse order of construction.
    gate_.close(*services_.time);
    if (irq_attached_) {
      services_.interrupts->detach(irq_number_, mdp4_ ? &QcomDisplayMdpInstance::on_mdp4_interrupt : &QcomDisplayMdpInstance::on_mdss_interrupt,
                                   this);
    }
    if (out_irq_attached_) services_.interrupts->detach(out_irq_number_, &QcomDisplayMdpInstance::on_output_interrupt, this);
    irq_attached_ = out_irq_attached_ = hdmi_routed_ = false;
    device_ = UniquePointer<QcomDisplayDevice>();   // (its destructor takes the display down and stops the connector)
    hdmi_.reset();
    scanout_ = nullptr;
    mdp5_scanout_.reset();
    mdp4_scanout_.reset();
    if (mdp5_core_) mdp5_core_->shut_down();
    mdp5_core_.reset();
    if (mdp4_core_) mdp4_core_->shut_down();
    mdp4_core_.reset();
    // A suspended wrapper is already off.
    if (mdss_power_ && !suspended_) (void)mdss_power_->power_down();
    mdss_power_.reset();
    mdss_.reset();
    hdmi_node_ = nullptr;
    suspended_ = false;
    windows_.reset();
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  bool mdp4_;
  FixedString<96> status_;
  FirmwareResources firmware_resources_;
  RegisterWindows windows_{services_};
  const driver::PlatformDevice* hdmi_node_ = nullptr;
  Optional<Mdss> mdss_;
  Optional<MdssPower> mdss_power_;
  Optional<Mdp5Core> mdp5_core_;
  Optional<Mdp4Core> mdp4_core_;
  Optional<Mdp5Scanout> mdp5_scanout_;
  Optional<Mdp4Scanout> mdp4_scanout_;
  IScanout* scanout_ = nullptr;
  HdmiConnector hdmi_;
  UniquePointer<QcomDisplayDevice> device_;
  uint32_t irq_number_ = 0, out_irq_number_ = 0;
  bool irq_attached_ = false, out_irq_attached_ = false, hdmi_routed_ = false, started_ = false,
       suspended_ = false;
  RoutineGate gate_;
};

}  // namespace

uint64_t mdp4_board_core_clock(const driver::IPlatformBus& bus) {
  for (const SocClock& soc : kMdp4BoardClocks) {
    for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
      const driver::PlatformDevice* node = bus.device(i);
      if (!node) continue;
      for (uint32_t c = 0; c < node->compatible_count; ++c)
        if (node->compatible[c].view().contains(soc.soc)) return soc.hz;
    }
  }
  return 0;
}

UniquePointer<driver::IDriverInstance> create_mdp_instance(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<QcomDisplayMdpInstance>(*services.allocator, context);
}

}  // namespace hardware::qcom_display
