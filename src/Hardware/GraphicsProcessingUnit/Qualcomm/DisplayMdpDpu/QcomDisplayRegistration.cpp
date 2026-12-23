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

// The QcomDisplay unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14) and its instance.
//
// The device tree describes the display as a tree under the MDSS node (`qcom,<soc>-mdss`, DisplayMdpDpu.md 4.1): the DPU
// (`qcom,<soc>-dpu`), the DSI hosts and PHYs, and the DisplayPort / eDP controllers with the PHYs they reference. The unit matches only the
// MDSS node (one instance per MDSS: SC8280XP and SA8775P have two) and finds its children on DriverServices::platform:
//   - the DPU node of the same SoC whose `mdp` region starts at the MDSS + 0x1000 (4.1; the nearest above the MDSS otherwise);
//   - the DP / eDP controllers: enabled nodes with a `qcom,<x>-dp` or `qcom,<x>-edp` compatible whose AHB start is a controller of
//     the 7.9 table for <x> (the SoC, or a `-mdss0` / `-mdss1` row of it); the eDP controller is preferred (the built-in panel), else the
//     first DP controller in tree order;
//   - that controller's PHY through its `phys` reference: a QMP USB/DP combo PHY (one region cut by the DpPhy 6.1 offsets) or an
//     eDP/DP PHY (regions DP_PHY, TX0, TX1, PLL);
//   - without a DP / eDP controller, the HDMI transmitter (`qcom,hdmi-tx-<x>`, MSM8996 and MSM8998: the INTF of type HDMI) whose
//     `core_physical` region lies within the MDSS, and its 8996 or 8998 QMP PHY through `phys` (regions `hdmi_pll`, `hdmi_tx_l0` ..
//     `hdmi_tx_l3`, `hdmi_phy`, by name or in that order).
// Every window is mapped through driver_register_space(), so the same code runs on the machine and against tests/FakeQcomDisplayBoard.hpp.
//
// Interrupts (4.2, 14.1): the MDSS line is attached; its chained dispatch hands the MDP child to the DPU interrupt block, the eDP child
// (bit 12) to the DP controller when the controller's interrupt is that child bit, and the HDMI child (bit 8) to the HDMI output. A controller whose interrupt is another number, a
// line that could not be attached, or an image without interrupt delivery is polled from the wait loops (DriverArchitecture.md 3.11).
//
// Without a platform clock driver (services.resources null) every resource answers Unsupported and is left as the firmware set it; the
// DisplayPort link clocks cannot be left so (12.7.4), so a link then fails and the status says why.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCompatibleData.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiConnector.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInstanceSupport.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdpInstance.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::qcom_display {

namespace {

constexpr StringView kQcomPrefix = "qcom,", kMdssSuffix = "-mdss", kDpuSuffix = "-dpu", kDpSuffix = "-dp", kEdpSuffix = "-edp";
constexpr uint64_t kDpuOffset = 0x1000;              // 4.1: the `mdp` region starts at MDSS + 0x1000 on DPU >= 3.0
constexpr uint64_t kDpuSearchWindow = 0x100000;      // a DPU or DP controller further than this from the MDSS belongs to another one
constexpr uint8_t kDisplayOwner = 0;                  // the resource manager's owner number of the one display path
constexpr uint32_t kMdssChildDp = static_cast<uint32_t>(MdssChild::Edp), kMdssChildHdmi = static_cast<uint32_t>(MdssChild::Hdmi);
constexpr uint32_t kFirstSharedInterrupt = 32;        // GIC: INTIDs below 32 are SGIs and PPIs, so a smaller number is an MDSS child bit
constexpr uint8_t kComboPhyLanes = 2;                 // Type-C DP alternate mode beside USB 3 (see the status file)
constexpr uint32_t kMaxLinkRateKhz = 810'000;         // HBR3: the highest rate both PHY kinds take (15.8 step 2)

// The <x> of "qcom,<x><suffix>", or empty.
StringView middle(StringView text, StringView suffix) {
  if (!text.starts_with(kQcomPrefix) || !text.ends_with(suffix) || text.size() <= kQcomPrefix.size() + suffix.size()) return StringView();
  return StringView(text.data() + kQcomPrefix.size(), text.size() - kQcomPrefix.size() - suffix.size());
}

const driver::PlatformDevice* find_dpu(const driver::IPlatformBus& bus, StringView soc, uint64_t mdss_base) {
  FixedString<48> wanted;
  if (!wanted.assign(kQcomPrefix) || !wanted.append(soc) || !wanted.append(kDpuSuffix)) [[unlikely]] return nullptr;
  const driver::PlatformDevice* best = nullptr;
  uint64_t best_distance = kDpuSearchWindow;
  for (uint32_t nth = 0;; ++nth) {
    const driver::PlatformDevice* node = bus.find_compatible(wanted.view(), nth);
    if (!node) break;
    const driver::PlatformRange* mdp = node->range("mdp");
    if (!node->enabled || !mdp || mdp->base < mdss_base) continue;
    const uint64_t distance = mdp->base - mdss_base;
    if (distance == kDpuOffset) return node;
    if (distance < best_distance) {
      best_distance = distance;
      best = node;
    }
  }
  return best;
}

// A DP / eDP controller node: its 7.9 row and index, and whether it is eDP.
struct DpCandidate {
  const driver::PlatformDevice* node = nullptr;
  const DpControllerConfig* config = nullptr;
  uint8_t index = 0;
  bool edp = false;
};

bool match_dp(const driver::PlatformDevice& node, DpCandidate* out) {
  if (!node.enabled || node.range_count == 0) return false;
  const uint64_t base = node.ranges[0].base;
  for (uint32_t c = 0; c < node.compatible_count; ++c) {
    const StringView compatible = node.compatible[c].view();
    const bool edp = !middle(compatible, kEdpSuffix).empty();
    const StringView soc = edp ? middle(compatible, kEdpSuffix) : middle(compatible, kDpSuffix);
    if (soc.empty()) continue;
    // The SoC's own row, or one of its per-MDSS rows.
    static constexpr StringView kRowSuffix[3] = {"", "-mdss0", "-mdss1"};
    for (const StringView& suffix : kRowSuffix) {
      FixedString<48> row;
      if (!row.assign(soc) || !row.append(suffix)) continue;
      const DpControllerConfig* config = find_dp_controller_config(row.view());
      if (!config) continue;
      const int32_t index = dp_controller_index(*config, base);
      if (index < 0) continue;
      out->node = &node;
      out->config = config;
      out->index = static_cast<uint8_t>(index);
      out->edp = edp || (config->edp_mask & (1u << index)) != 0;
      return true;
    }
  }
  return false;
}

// The controller this MDSS drives: an eDP one first, else the first DP one in tree order. A controller belongs to the MDSS whose register
// block holds it (its AHB start lies within the MDSS's 1 MiB, as every 7.9 row does: SC8280XP and SA8775P have a second MDSS elsewhere).
bool find_dp(const driver::IPlatformBus& bus, uint64_t mdss_base, DpCandidate* out) {
  DpCandidate first{};
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    DpCandidate candidate{};
    if (!node || !match_dp(*node, &candidate)) continue;
    const uint64_t base = node->ranges[0].base;
    if (base < mdss_base || base - mdss_base >= kDpuSearchWindow) continue;
    if (candidate.edp) {
      *out = candidate;
      return true;
    }
    if (!first.node) first = candidate;
  }
  if (!first.node) return false;
  *out = first;
  return true;
}

// The HDMI transmitter of this MDSS (one per SoC), by the same 1 MiB rule as the DP controllers.
const driver::PlatformDevice* find_hdmi(const driver::IPlatformBus& bus, uint64_t mdss_base) {
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !node->enabled || !is_hdmi_transmitter(*node)) continue;
    const driver::PlatformRange* core = hdmi_core_range(*node);
    if (core && core->base >= mdss_base && core->base - mdss_base < kDpuSearchWindow) return node;
  }
  return nullptr;
}

class QcomDisplayInstance final : public driver::IDriverInstance {
 public:
  explicit QcomDisplayInstance(const driver::DriverBindContext& context) : services_(context.services), mdss_node_(*context.platform_device) {
    (void)status_.assign("not started");
  }
  ~QcomDisplayInstance() { release(); }

  const char* name() const override { return "Qualcomm MDSS display"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] {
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
    if (!started_) return true;
    (void)device_->suspend();
    // No routine may be reading the MDSS, DPU or DP registers when their clocks and the GDSC go off.
    gate_.close(*services_.time);
    dpu_->suspend();
    (void)status_.assign("suspended");
    return true;
  }

  bool resume() override {
    if (!started_) return true;
    if (dpu_->resume() != DpuStep::None) [[unlikely]] return fail_status("resume: the DPU did not come back");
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

  driver::IRegisterSpace* map(const driver::PlatformRange& range) { return windows_.map(range); }
  driver::IRegisterSpace* map(uint64_t base, uint64_t bytes) { return windows_.map(base, bytes); }

  [[nodiscard]] bool bring_up() {
    const driver::IPlatformBus& bus = *services_.platform;
    driver::ITimeSource& time = *services_.time;
    driver::IResourceControl& resources = services_.resources ? *services_.resources : firmware_resources_;
    // --- the MDSS and its DPU
    soc_ = soc_of_mdss_compatible(mdss_node_.compatible[0].view());
    for (uint32_t c = 1; soc_.empty() && c < mdss_node_.compatible_count; ++c) soc_ = soc_of_mdss_compatible(mdss_node_.compatible[c].view());
    if (soc_.empty()) [[unlikely]] return fail_status("not an MDSS node");
    const driver::PlatformRange* mdss_range = mdss_node_.range("mdss");
    if (!mdss_range && mdss_node_.range_count != 0) mdss_range = &mdss_node_.ranges[0];
    if (!mdss_range) [[unlikely]] return fail_status("MDSS node without registers");
    const driver::PlatformDevice* dpu_node = find_dpu(bus, soc_, mdss_range->base);
    if (!dpu_node) [[unlikely]] return fail_status("no DPU node beside the MDSS");
    const driver::PlatformRange* mdp_range = dpu_node->range("mdp");
    const driver::PlatformRange* vbif_range = dpu_node->range("vbif");
    if (!vbif_range) vbif_range = dpu_node->range("vbif_phys");
    if (!mdp_range || !vbif_range) [[unlikely]] return fail_status("DPU node without mdp / vbif registers");
    driver::IRegisterSpace* mdss = map(*mdss_range);
    driver::IRegisterSpace* mdp = map(*mdp_range);
    driver::IRegisterSpace* vbif = map(*vbif_range);
    driver::IRegisterSpace* vbif_nrt = nullptr;
    if (const driver::PlatformRange* nrt = dpu_node->range("vbif_nrt")) vbif_nrt = map(*nrt);
    if (!mdss || !mdp || !vbif) [[unlikely]] return fail_status("display registers could not be mapped");

    // --- the output: a DisplayPort / eDP controller, else the HDMI transmitter, and its PHY (before anything is powered: a board without
    // one is not driven)
    DpCandidate dp{};
    const bool have_dp = find_dp(bus, mdss_range->base, &dp);
    const driver::PlatformDevice* hdmi_node = have_dp ? nullptr : find_hdmi(bus, mdss_range->base);
    if (!have_dp && !hdmi_node) [[unlikely]]
      return fail_status("no DisplayPort, eDP or HDMI controller (DSI panels are not driven: no panel drivers)");
    driver::IRegisterSpace* ahb = nullptr;
    driver::IRegisterSpace* aux = nullptr;
    driver::IRegisterSpace* link = nullptr;
    driver::IRegisterSpace* p0 = nullptr;
    DpLinkSettings settings;
    if (have_dp) {
      DpRegion regions[driver::PlatformDevice::kMaxRanges];
      for (uint32_t r = 0; r < dp.node->range_count; ++r) regions[r] = DpRegion{dp.node->ranges[r].base, dp.node->ranges[r].bytes};
      DpRegions split{};
      if (!split_dp_regions(ArrayView<const DpRegion>(regions, dp.node->range_count), &split)) [[unlikely]]
        return fail_status("DisplayPort controller registers not as 4.1 describes them");
      ahb = map(split.ahb.base, split.ahb.size);
      aux = map(split.aux.base, split.aux.size);
      link = map(split.link.base, split.link.size);
      p0 = map(split.stream[0].base, split.stream[0].size);
      if (!ahb || !aux || !link || !p0) [[unlikely]] return fail_status("DisplayPort registers could not be mapped");
      const driver::PlatformReference* phy_ref = dp.node->reference(driver::PlatformReferenceKind::Phy, "dp");
      if (!phy_ref) phy_ref = dp.node->reference(driver::PlatformReferenceKind::Phy, "");
      const driver::PlatformDevice* phy_node = phy_ref ? bus.by_phandle(phy_ref->provider) : nullptr;
      if (!phy_node || phy_node->range_count == 0) [[unlikely]] return fail_status("DisplayPort controller without its PHY");
      settings.edp = dp.edp;
      settings.source_max_rate_khz = kMaxLinkRateKhz;
      if (!make_phy(*phy_node, dp.edp, time, resources, &settings)) [[unlikely]] return false;
    }
    const driver::PlatformDevice& out_node = have_dp ? *dp.node : *hdmi_node;

    // --- 7.1 and 7.2
    dpu_.emplace(DpuSpaces{*mdss, *mdp, *vbif, vbif_nrt}, resources, mdss_node_, *dpu_node, time);
    DpuPlatform platform;
    platform.soc = soc_;
    if (!ubwc_config_for_soc(soc_, &platform.ubwc)) platform.ubwc = UbwcConfig{ubwc::kNone, 0, false, false};   // linear scanout needs none
    const DpuStep step = dpu_->bring_up(platform);
    if (step != DpuStep::None) [[unlikely]] return fail_status("DPU bring-up failed", dpu_step_name(step));
    const Catalog& catalog = *dpu_->catalog();
    if (!dpu_->top() || !dpu_->vbif() || !dpu_->interrupts()) [[unlikely]] return fail_status("DPU bring-up incomplete");

    // --- interrupts: the MDSS line (4.2); the DP controller rides on its child bit 12 when its interrupt is that bit, the HDMI
    // transmitter on child bit 8.
    const uint32_t child = have_dp ? kMdssChildDp : kMdssChildHdmi;
    const bool out_on_mdss = out_node.interrupt_count == 0 ? !have_dp : out_node.interrupts[0].number == child;
    if (services_.interrupts && mdss_node_.interrupt_count != 0) {
      const driver::PlatformInterrupt& line = mdss_node_.interrupts[0];
      irq_attached_ = services_.interrupts->attach(line.number, line.level, line.active_high, &QcomDisplayInstance::on_interrupt, this, "qcom-mdss");
      irq_number_ = line.number;
    }
    const bool out_delivered = irq_attached_ && out_on_mdss;
    if (out_node.interrupt_count != 0 && out_node.interrupts[0].number >= kFirstSharedInterrupt && services_.interrupts) {
      // An output with a line of its own (not an MDSS child): attached separately.
      const driver::PlatformInterrupt& line = out_node.interrupts[0];
      dp_irq_attached_ = services_.interrupts->attach(line.number, line.level, line.active_high, &QcomDisplayInstance::on_dp_interrupt, this,
                                                      have_dp ? "qcom-dp" : "qcom-hdmi");
      dp_irq_number_ = line.number;
    }
    dp_routed_ = out_delivered && have_dp;
    hdmi_routed_ = out_delivered && !have_dp;

    // --- the display path and the connector
    rm_.emplace(catalog);
    ScanoutBus scanout_bus{&resources, &mdss_node_, dpu_->limits().max_core_clk_hz};
    scanout_.emplace(*mdp, catalog, *dpu_->top(), *dpu_->vbif(), *dpu_->interrupts(), events_, *rm_, time, irq_attached_, kDisplayOwner, scanout_bus);
    const bool controller_delivered = out_delivered || dp_irq_attached_;
    const char* name = "Qualcomm HDMI";
    uint8_t index = 0;
    if (have_dp) {
      controller_.emplace(*ahb, *aux, time, dp.edp);
      dp_aux_.emplace(*controller_, time, controller_delivered, phy_port()->aux_calibration());
      dp_link_.emplace(*controller_, *dp_aux_, *ahb, *link, *p0, time, phy_port()->link_phy(), resources, *dp.node, controller_delivered);
      output_.emplace(*controller_, *dp_aux_, *dp_link_, *phy_port(), resources, *dp.node, time, controller_delivered, settings, dp.config->wide_bus);
      out_ = output_.get();
      name = dp.edp ? "Qualcomm eDP" : "Qualcomm DisplayPort";
      index = dp.index;
    } else {
      // The transmitter and its PHY (the 8996 / 8998 QMP PHY on these SoCs) through the shared connector.
      if (const char* why = hdmi_.build(windows_, bus, *hdmi_node, time, resources, controller_delivered); why != nullptr) [[unlikely]] {
        return fail_status(why);
      }
      out_ = hdmi_.output();
    }
    device_ = UniquePointer<QcomDisplayDevice>::make(*services_.allocator, *services_.allocator, *out_, *scanout_, time, index, name);
    if (!device_) [[unlikely]] return fail_status("out of memory");
    gate_.open();
    if (!device_->initialize()) [[unlikely]] {
      if (device_->last_error() == DeviceError::NotStarted) return fail_status(have_dp ? "DisplayPort controller" : "HDMI transmitter", device_->output_error_text());
      if (device_->last_error() == DeviceError::Scanout) return fail_status("display path", scanout_error_name(device_->scanout_error()));
      return fail_status("display", device_error_name(device_->last_error()));
    }
    return true;
  }

  [[nodiscard]] bool make_phy(const driver::PlatformDevice& phy_node, bool edp, driver::ITimeSource& time, driver::IResourceControl& resources,
                              DpLinkSettings* settings) {
    for (uint32_t c = 0; c < phy_node.compatible_count; ++c) {
      const StringView compatible = phy_node.compatible[c].view();
      if (const QmpComboConfig* combo = find_qmp_combo_config(compatible)) {
        if (!combo->offsets) [[unlikely]] return fail_status("combo PHY without a single-region layout");
        if (phy_node.ranges[0].bytes < QmpDpPhyWindows::region_bytes(*combo->offsets)) [[unlikely]] return fail_status("combo PHY region too small");
        driver::IRegisterSpace* region = map(phy_node.ranges[0]);
        if (!region) [[unlikely]] return fail_status("combo PHY registers could not be mapped");
        qmp_windows_.emplace(*region, *combo->offsets);
        qmp_phy_.emplace(qmp_windows_->blocks(), time, resources, phy_node, *combo);
        QmpDpPhyOptions options;
        options.usb_active = true;   // USB 3 keeps the other two lanes (no Type-C port manager to ask for four DP lanes)
        qmp_port_.emplace(*qmp_phy_, options);
        settings->source_lanes = kComboPhyLanes;
        return true;
      }
      if (const EdpPhyConfig* config = find_edp_phy_config(compatible)) {
        if (phy_node.range_count < 4) [[unlikely]] return fail_status("eDP PHY without its four regions");
        driver::IRegisterSpace* spaces[4] = {};
        for (uint32_t r = 0; r < 4; ++r) {
          spaces[r] = map(phy_node.ranges[r]);
          if (!spaces[r]) [[unlikely]] return fail_status("eDP PHY registers could not be mapped");
        }
        edp_phy_.emplace(EdpPhyBlocks{*spaces[0], *spaces[1], *spaces[2], *spaces[3]}, time, resources, phy_node, *config);
        edp_port_.emplace(*edp_phy_, edp);
        settings->source_lanes = 4;
        return true;
      }
    }
    return fail_status("PHY not known to this unit");
  }

  IDpOutputPhy* phy_port() {
    if (qmp_port_) return qmp_port_.get();
    return edp_port_.get();
  }

  static const char* dpu_step_name(DpuStep step) {
    switch (step) {
      case DpuStep::None: return "none";
      case DpuStep::BadArgument: return "no SoC name";
      case DpuStep::NoCatalog: return "SoC not in the catalog";
      case DpuStep::MdssPower: return "MDSS power";
      case DpuStep::DeviceGone: return "registers read all ones";
      case DpuStep::Ubwc: return "UBWC";
      case DpuStep::Clock: return "DPU clocks";
      case DpuStep::Iommu: return "IOMMU";
      case DpuStep::Routing: return "DP routing";
    }
    return "unknown";
  }

  // The MDSS line (fast routine: registers and atomics only).
  static bool on_interrupt(void* context) {
    QcomDisplayInstance* self = static_cast<QcomDisplayInstance*>(context);
    const RoutineGuard guard(self->gate_);
    if (!guard.entered()) return false;
    return self->dpu_->mdss().dispatch(&QcomDisplayInstance::on_child, self) != 0;
  }
  static void on_child(void* context, MdssChild child) {
    QcomDisplayInstance* self = static_cast<QcomDisplayInstance*>(context);
    if (child == MdssChild::Mdp) {
      if (DpuInterrupts* irqs = self->dpu_->interrupts()) (void)irqs->dispatch(&IrqEvents::handler, &self->events_);
    } else if (child == MdssChild::Edp && self->dp_routed_) {
      (void)self->controller_->handle_interrupt();
    } else if (child == MdssChild::Hdmi && self->hdmi_routed_) {
      (void)self->hdmi_.output()->handle_interrupt();
    }
  }
  static bool on_dp_interrupt(void* context) {
    QcomDisplayInstance* self = static_cast<QcomDisplayInstance*>(context);
    const RoutineGuard guard(self->gate_);
    if (!guard.entered()) return false;
    return self->out_->handle_interrupt();
  }

  void release() {
    // The interrupt routines first (detach returns once no core is inside them), then everything in reverse order of construction.
    gate_.close(*services_.time);
    if (irq_attached_) services_.interrupts->detach(irq_number_, &QcomDisplayInstance::on_interrupt, this);
    if (dp_irq_attached_) services_.interrupts->detach(dp_irq_number_, &QcomDisplayInstance::on_dp_interrupt, this);
    irq_attached_ = dp_irq_attached_ = dp_routed_ = hdmi_routed_ = false;
    device_ = UniquePointer<QcomDisplayDevice>();   // (its destructor takes the display down and stops the connector)
    out_ = nullptr;
    output_.reset();
    hdmi_.reset();
    dp_link_.reset();
    dp_aux_.reset();
    controller_.reset();
    scanout_.reset();
    rm_.reset();
    qmp_port_.reset();
    edp_port_.reset();
    qmp_phy_.reset();
    edp_phy_.reset();
    qmp_windows_.reset();
    if (dpu_) dpu_->shut_down();
    dpu_.reset();
    windows_.reset();
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& mdss_node_;
  FixedString<96> status_;
  StringView soc_;
  FirmwareResources firmware_resources_;
  RegisterWindows windows_{services_};
  Optional<DpuCore> dpu_;
  IrqEvents events_;
  Optional<ResourceManager> rm_;
  Optional<DpuScanout> scanout_;
  Optional<QmpDpPhyWindows> qmp_windows_;
  Optional<QmpDpPhy> qmp_phy_;
  Optional<EdpPhy> edp_phy_;
  Optional<QmpDpOutputPhy> qmp_port_;
  Optional<EdpOutputPhy> edp_port_;
  Optional<DpController> controller_;
  Optional<DpAux> dp_aux_;
  Optional<DpLink> dp_link_;
  Optional<DpOutput> output_;
  HdmiConnector hdmi_;
  IDisplayOutput* out_ = nullptr;
  UniquePointer<QcomDisplayDevice> device_;
  uint32_t irq_number_ = 0, dp_irq_number_ = 0;
  bool irq_attached_ = false, dp_irq_attached_ = false, dp_routed_ = false, hdmi_routed_ = false, started_ = false;
  RoutineGate gate_;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<QcomDisplayInstance>(*services.allocator, context);
}

}  // namespace

StringView soc_of_mdss_compatible(StringView compatible) { return middle(compatible, kMdssSuffix); }

void register_qcom_display(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "qcom-display";
  description.kind = driver::DriverKind::Display;
  description.compatible = ArrayView<const StringView>(compatible_data::kMdssCompatibles);
  description.create = &create;
  (void)registry.add(description);
  // The MDP5 (`qcom,mdss` with its `qcom,mdp5` child) and MDP4 (`qcom,mdp4`) bindings: QcomDisplayMdpInstance.cpp.
  driver::DriverDescription legacy;
  legacy.name = "qcom-display-mdp";
  legacy.kind = driver::DriverKind::Display;
  legacy.compatible = ArrayView<const StringView>(kMdpBindingCompatibles);
  legacy.create = &create_mdp_instance;
  (void)registry.add(legacy);
}

}  // namespace hardware::qcom_display
