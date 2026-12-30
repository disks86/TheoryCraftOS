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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;

namespace {

constexpr StringView kTegraPrefix = "nvidia,tegra";
constexpr uint32_t kNoPhandle = 0;

// Whether one of the node's compatibles is "nvidia,tegra<digits><suffix>" (any SoC: the objects check that the block is one of this SoC's).
bool tegra_compatible(const driver::PlatformDevice& node, StringView suffix) {
  for (uint32_t c = 0; c < node.compatible_count; ++c) {
    const StringView text = node.compatible[c].view();
    if (!text.starts_with(kTegraPrefix) || !text.ends_with(suffix) || text.size() <= kTegraPrefix.size() + suffix.size()) continue;
    bool digits = true;
    for (uint64_t i = kTegraPrefix.size(); i < text.size() - suffix.size(); ++i) digits &= static_cast<uint32_t>(text[i] - '0') < 10;
    if (digits) return true;
  }
  return false;
}

// The cells of a property of big-endian 32-bit cells; the number read, or -1 when it is absent or not a whole number of cells.
int32_t cells(const driver::IPlatformBus& bus, const driver::PlatformDevice& node, StringView name, uint32_t* out, uint32_t capacity) {
  ConstByteView bytes;
  if (!bus.property(node, name, &bytes)) return -1;
  if (bytes.size() % 4 != 0 || bytes.size() / 4 > capacity) [[unlikely]] return -1;
  ByteReader reader(bytes);
  const uint32_t n = static_cast<uint32_t>(bytes.size() / 4);
  for (uint32_t i = 0; i < n; ++i) out[i] = reader.be32();
  return reader.ok() ? static_cast<int32_t>(n) : -1;
}

Optional<uint32_t> one_cell(const driver::IPlatformBus& bus, const driver::PlatformDevice& node, StringView name) {
  uint32_t value = 0;
  if (cells(bus, node, name, &value, 1) != 1) return Optional<uint32_t>();
  return value;
}

// The node a one-cell phandle property names, if it is a device of the bus.
const driver::PlatformDevice* phandle_node(const driver::IPlatformBus& bus, const driver::PlatformDevice& node, StringView name) {
  const Optional<uint32_t> phandle = one_cell(bus, node, name);
  if (!phandle.has_value() || phandle.value() == kNoPhandle) return nullptr;
  return bus.by_phandle(phandle.value());
}

void interrupt_of(const driver::PlatformDevice& node, uint32_t* number, bool* has, bool* level, bool* active_high) {
  if (node.interrupt_count == 0) return;
  *number = node.interrupts[0].number;
  *has = true;
  *level = node.interrupts[0].level;
  *active_high = node.interrupts[0].active_high;
}

bool supply_ok(driver::ResourceStatus status) {
  // Not described, or a fixed supply the platform cannot switch: on as the board made it.
  return status == driver::ResourceStatus::Ok || status == driver::ResourceStatus::NotFound || status == driver::ResourceStatus::Unsupported;
}

}  // namespace

bool is_display_head_node(const driver::PlatformDevice& node) { return tegra_compatible(node, "-dc"); }

int NvTegraPanel::prepare() {
  if (powered_) return 0;
  if (resources_) {
    const driver::ResourceStatus status = resources_->supply_enable(node_, "power");
    if (!supply_ok(status)) [[unlikely]] return E::kEio;
    powered_ = status == driver::ResourceStatus::Ok;
  }
  return 0;
}

void NvTegraPanel::unprepare() {
  if (!powered_) return;
  (void)resources_->supply_disable(node_, "power");
  powered_ = false;
}

bool NvTegraDisplay::fail(const char* why) {
  (void)status_.assign(why);
  return false;
}

void NvTegraDisplay::note(const char* what) {
  if (!status_.empty()) (void)status_.append("; ");
  (void)status_.append(what);
}

driver::IRegisterSpace* NvTegraDisplay::map(const driver::PlatformDevice& node, driver::MmioRegisterSpace& storage) {
  if (node.range_count == 0) [[unlikely]] return nullptr;
  return driver::driver_register_space(config_.services, node.ranges[0].base, node.ranges[0].bytes, storage);
}

Optional<uint32_t> NvTegraDisplay::head_syncpoint(uint32_t pipe) const {
  if (pipe >= kMaxHeads || !heads_[pipe]) return Optional<uint32_t>();
  return heads_[pipe]->syncpoint;
}

bool NvTegraDisplay::start(const Config& config) {
  if (running_) return true;
  const driver::DriverServices& s = config.services;
  if (!config.soc || !config.syncpoints || !s.allocator || !s.time || !s.platform) [[unlikely]] return fail("no display: the services are incomplete");
  config_ = config;
  status_.clear();
  described_ = false;
  for (uint32_t i = 0, count = s.platform->device_count(); i < count && !described_; ++i) {
    const driver::PlatformDevice* node = s.platform->device(i);
    described_ = node && node->enabled &&
                 (tegra_compatible(*node, "-dc") || tegra_compatible(*node, "-display") || tegra_compatible(*node, "-sor") ||
                  tegra_compatible(*node, "-sor1") || tegra_compatible(*node, "-hdmi"));
  }
  if (config.soc->soc == NvTegraSoc::Tegra234 || config.soc->soc == NvTegraSoc::Tegra264) [[unlikely]] {
    return fail("no display: the Tegra234/264 display goes through the DCE (instance nv-tegra-display)");
  }
  if (!build_hub()) [[unlikely]] {
    stop();
    return false;
  }
  build_heads();
  if (head_count_ == 0) [[unlikely]] {
    stop();
    return fail("no display: no display controller node");
  }
  release_vblank_reservations();
  build_dpaux_and_sors();
  build_hdmi();
  if (!add_outputs()) [[unlikely]] {
    stop();
    return false;
  }
  running_ = true;
  // "2 heads, connectors: DP-1 HDMI-1, showing DP-1" (and what was left out).
  FixedString<160> notes = status_;
  status_.clear();
  (void)status_.append_uint(head_count_);
  (void)status_.append(head_count_ == 1 ? " head, connectors:" : " heads, connectors:");
  for (uint32_t i = 0; i < device_->connector_count(); ++i) {
    ConnectorInfo info;
    if (!device_->connector_info(i, &info)) continue;
    (void)status_.append(" ");
    (void)status_.append(info.name);
  }
  if (device_->showing()) {
    ConnectorInfo info;
    if (device_->connector_info(device_->shown_connector(), &info)) {
      (void)status_.append(", showing ");
      (void)status_.append(info.name);
    }
  } else {
    (void)status_.append(", no monitor");
  }
  if (!notes.empty()) {
    (void)status_.append(" (");
    (void)status_.append(notes.view());
    (void)status_.append(")");
  }
  return true;
}

bool NvTegraDisplay::build_hub() {
  const tables::DcFeatures* features = dc_features(config_.soc->soc);
  if (!features || !features->has_nvdisplay) return true;
  const driver::IPlatformBus& bus = *config_.services.platform;
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !node->enabled || !tegra_compatible(*node, "-display")) continue;
    UniquePointer<NvTegraDisplayHub> hub = UniquePointer<NvTegraDisplayHub>::make(*config_.services.allocator);
    if (!hub) [[unlikely]] return fail("no display: out of memory");
    NvTegraDisplayHub::Config hc;
    hc.device = node;
    hc.soc = config_.soc;
    hc.resources = config_.services.resources;
    hc.time = config_.services.time;
    if (!hub->initialize(hc)) [[unlikely]] return fail("no display: the display hub could not be set up");
    hub_ = static_cast<UniquePointer<NvTegraDisplayHub>&&>(hub);
    return true;
  }
  return fail("no display: no display hub node");
}

void NvTegraDisplay::build_heads() {
  const driver::IPlatformBus& bus = *config_.services.platform;
  // The DC nodes by pipe, so that DC0 exists before the Tegra20 DC1 that is coupled to it.
  const driver::PlatformDevice* by_pipe[kMaxHeads] = {};
  uint32_t seen = 0;
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !tegra_compatible(*node, "-dc")) continue;
    const uint32_t place = seen++;
    if (!node->enabled) continue;
    const Optional<uint32_t> head = one_cell(bus, *node, "nvidia,head");
    const uint32_t pipe = head.has_value() ? head.value() : place;
    if (pipe >= kMaxHeads || by_pipe[pipe]) [[unlikely]] {
      note("a DC node with a bad or repeated nvidia,head left out");
      continue;
    }
    by_pipe[pipe] = node;
  }
  for (uint32_t pipe = 0; pipe < kMaxHeads; ++pipe) {
    const driver::PlatformDevice* node = by_pipe[pipe];
    if (!node) continue;
    UniquePointer<HeadSlot> slot = UniquePointer<HeadSlot>::make(*config_.services.allocator);
    if (!slot) [[unlikely]] continue;
    NvTegraDc::Config c;
    c.device = node;
    c.soc = config_.soc;
    c.pipe = pipe;
    c.registers = map(*node, slot->storage);
    c.resources = config_.services.resources;
    c.time = config_.services.time;
    c.interrupts = config_.services.interrupts;
    interrupt_of(*node, &c.interrupt_number, &c.has_interrupt, &c.interrupt_level, &c.interrupt_active_high);
    if (config_.soc->soc == NvTegraSoc::Tegra20 && pipe == 1 && heads_[0]) c.coupled = &heads_[0]->dc;
    c.hub = hub_.get();
    // 7.2 step 3: the syncpoint the head increments at every vsync (CONT_SYNCPT_VSYNC takes an 8-bit id).
    Optional<uint32_t> syncpoint = config_.syncpoints->allocate();
    if (syncpoint.has_value() && syncpoint.value() > 0xFF) {
      config_.syncpoints->free(syncpoint.value());
      syncpoint = Optional<uint32_t>();
    }
    c.syncpoint = syncpoint;
    if (!c.registers || !slot->dc.initialize(c)) [[unlikely]] {
      if (syncpoint.has_value()) config_.syncpoints->free(syncpoint.value());
      note("a DC node could not be driven");
      continue;
    }
    if (hub_ && !hub_->add_head(&slot->dc)) [[unlikely]] {
      if (syncpoint.has_value()) config_.syncpoints->free(syncpoint.value());
      note("a head the hub refused left out");
      continue;
    }
    slot->syncpoint = syncpoint;
    slot->node = node;
    heads_[pipe] = static_cast<UniquePointer<HeadSlot>&&>(slot);
    ++head_count_;
  }
}

// 6.4: on HW01/02 the boot loader's vblank syncpoints (26 + pipe) are the DCs' until the DCs have been reset; one power cycle takes each head
// through its reset.
void NvTegraDisplay::release_vblank_reservations() {
  for (uint32_t pipe = 0; pipe < kMaxHeads; ++pipe) {
    if (!heads_[pipe]) continue;
    NvTegraDc& dc = heads_[pipe]->dc;
    if (dc.power_get() == 0) dc.power_put();
    if (dc.reset_done() && config_.soc->reserves_vblank_syncpoints) config_.syncpoints->release_vblank_reservation(pipe);
    if (!dc.reset_done()) note("a head did not come out of reset");
  }
}

NvTegraDisplay::DpauxSlot* NvTegraDisplay::dpaux_for(const driver::PlatformDevice& node) {
  for (UniquePointer<DpauxSlot>& slot : dpaux_) {
    if (slot && slot->node == &node) return slot.get();
  }
  if (!node.enabled || !tegra_compatible(node, "-dpaux") || dpaux_count_ >= kMaxDpaux) [[unlikely]] return nullptr;
  allocators::IAllocator& allocator = *config_.services.allocator;
  UniquePointer<DpauxSlot> slot = UniquePointer<DpauxSlot>::make(allocator);
  if (!slot) [[unlikely]] return nullptr;
  NvTegraDpaux::Config c;
  c.device = &node;
  c.soc = config_.soc;
  c.registers = map(node, slot->storage);
  c.resources = config_.services.resources;
  c.time = config_.services.time;
  c.interrupts = config_.services.interrupts;
  interrupt_of(node, &c.interrupt_number, &c.has_interrupt, &c.interrupt_level, &c.interrupt_active_high);
  if (!c.registers || !slot->aux.initialize(c) || slot->aux.start() != 0) [[unlikely]] return nullptr;
  slot->node = &node;
  slot->ddc = UniquePointer<NvTegraDpauxDdc>::make(allocator, slot->aux, *config_.services.time);
  slot->channel = UniquePointer<NvTegraSorAuxChannel>::make(allocator, slot->aux);
  if (!slot->ddc || !slot->channel) [[unlikely]] {
    slot->aux.stop();
    return nullptr;
  }
  dpaux_[dpaux_count_] = static_cast<UniquePointer<DpauxSlot>&&>(slot);
  return dpaux_[dpaux_count_++].get();
}

void NvTegraDisplay::build_dpaux_and_sors() {
  const driver::IPlatformBus& bus = *config_.services.platform;
  allocators::IAllocator& allocator = *config_.services.allocator;
  for (uint32_t i = 0, count = bus.device_count(); i < count && sor_count_ < kMaxSors; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !node->enabled) continue;
    const bool sor1 = tegra_compatible(*node, "-sor1");
    if (!sor1 && !tegra_compatible(*node, "-sor")) continue;
    const NvTegraSorChip* chip = sor_chip(config_.soc->soc, sor1);
    if (!chip) [[unlikely]] continue;
    UniquePointer<SorSlot> slot = UniquePointer<SorSlot>::make(allocator);
    if (!slot) [[unlikely]] continue;
    NvTegraSor::Config c;
    c.device = node;
    c.soc = config_.soc;
    c.sor1 = sor1;
    if (chip->nvdisplay) c.index = one_cell(bus, *node, "nvidia,interface");
    uint32_t xbar[kSorXbarLanes] = {};
    if (cells(bus, *node, "nvidia,xbar-cfg", xbar, kSorXbarLanes) == static_cast<int32_t>(kSorXbarLanes)) {
      c.has_xbar = true;
      for (uint32_t l = 0; l < kSorXbarLanes; ++l) c.xbar[l] = static_cast<uint8_t>(xbar[l]);
    }
    c.registers = map(*node, slot->storage);
    c.resources = config_.services.resources;
    c.time = config_.services.time;
    c.interrupts = config_.services.interrupts;
    interrupt_of(*node, &c.interrupt_number, &c.has_interrupt, &c.interrupt_level, &c.interrupt_active_high);
    DpauxSlot* aux = nullptr;
    if (one_cell(bus, *node, "nvidia,dpaux").has_value()) {
      const driver::PlatformDevice* aux_node = phandle_node(bus, *node, "nvidia,dpaux");
      aux = aux_node ? dpaux_for(*aux_node) : nullptr;
      if (!aux) [[unlikely]] {
        note("a SOR whose DPAUX block could not be started left out");
        continue;
      }
      c.aux = aux->channel.get();
    }
    if (const driver::PlatformDevice* panel = phandle_node(bus, *node, "nvidia,panel")) {
      slot->panel = UniquePointer<NvTegraPanel>::make(allocator, *panel, config_.services.resources);
      c.panel = slot->panel.get();
    }
    if (!c.registers || !slot->sor.initialize(c)) [[unlikely]] {
      note("a SOR node could not be driven");
      continue;
    }
    const NvTegraSorConnector kind = slot->sor.connector();
    if (kind == NvTegraSorConnector::Lvds) {
      note("LVDS panel not driven (no panel timings)");
      continue;
    }
    if (slot->sor.start() != 0) [[unlikely]] {
      note("a SOR did not power up");
      continue;
    }
    const bool edp = kind == NvTegraSorConnector::Edp;
    if (kind == NvTegraSorConnector::Hdmi) {
      (void)slot->name.assign("HDMI-");
      (void)slot->name.append_uint(++hdmi_names_);
      slot->hdmi = UniquePointer<NvTegraSorHdmiOutput>::make(allocator, slot->sor, nullptr, slot->name.c_str());
    } else {
      (void)slot->name.assign(edp ? "eDP-" : "DP-");
      (void)slot->name.append_uint(edp ? ++edp_names_ : ++dp_names_);
      slot->dp = UniquePointer<NvTegraSorDpOutput>::make(allocator, slot->sor, aux->aux, *aux->ddc, edp, slot->name.c_str());
    }
    if (!slot->hdmi && !slot->dp) [[unlikely]] {
      slot->sor.stop();
      continue;
    }
    sors_[sor_count_++] = static_cast<UniquePointer<SorSlot>&&>(slot);
  }
}

void NvTegraDisplay::build_hdmi() {
  if (!hdmi_chip(config_.soc->soc)) return;
  const driver::IPlatformBus& bus = *config_.services.platform;
  allocators::IAllocator& allocator = *config_.services.allocator;
  for (uint32_t i = 0, count = bus.device_count(); i < count; ++i) {
    const driver::PlatformDevice* node = bus.device(i);
    if (!node || !node->enabled || !tegra_compatible(*node, "-hdmi")) continue;
    UniquePointer<HdmiSlot> slot = UniquePointer<HdmiSlot>::make(allocator);
    if (!slot) [[unlikely]] return;
    NvTegraHdmi::Config c;
    c.device = node;
    c.soc = config_.soc;
    c.registers = map(*node, slot->storage);
    c.resources = config_.services.resources;
    c.time = config_.services.time;
    c.interrupts = config_.services.interrupts;
    interrupt_of(*node, &c.interrupt_number, &c.has_interrupt, &c.interrupt_level, &c.interrupt_active_high);
    if (!c.registers || !slot->hdmi.initialize(c)) [[unlikely]] {
      note("the HDMI node could not be driven");
      return;
    }
    slot->output = UniquePointer<NvTegraHdmiBlockOutput>::make(allocator, slot->hdmi, nullptr, "HDMI-1");
    if (!slot->output) [[unlikely]] return;
    ++hdmi_names_;
    hdmi_ = static_cast<UniquePointer<HdmiSlot>&&>(slot);
    return;   // one HDMI block per SoC
  }
}

bool NvTegraDisplay::add_outputs() {
  NvTegraDc* head = nullptr;
  const driver::PlatformDevice* head_node = nullptr;
  for (UniquePointer<HeadSlot>& slot : heads_) {
    if (slot) {
      head = &slot->dc;
      head_node = slot->node;
      break;
    }
  }
  device_ = UniquePointer<NvTegraDisplayDevice>::make(*config_.services.allocator, *config_.services.allocator, *config_.services.time, *head,
                                                       "NVIDIA Tegra display");
  if (!device_) [[unlikely]] return fail("no display: out of memory");
  // 9.1: the head joins the shared domain through its `iommus` master; one that has none (or is behind another IOMMU) fetches bus addresses.
  const driver::PlatformReference* iommu = head_node ? head_node->reference(driver::PlatformReferenceKind::Iommu, StringView()) : nullptr;
  if (config_.shared && config_.shared->ready() && iommu && config_.shared->attach(*iommu)) {
    attached_head_ = head_node;
    device_->use_shared_domain(config_.shared);
  }
  uint32_t outputs = 0;
  // eDP first (the built-in panel is shown when it is there), then DP, then HDMI.
  for (int pass = 0; pass < 3; ++pass) {
    for (UniquePointer<SorSlot>& slot : sors_) {
      if (!slot) continue;
      INvTegraDisplayOutput* output = slot->dp ? static_cast<INvTegraDisplayOutput*>(slot->dp.get()) : slot->hdmi.get();
      const ConnectorType type = output->connector_type();
      const bool take = pass == 0 ? type == ConnectorType::Internal : pass == 1 ? type == ConnectorType::DisplayPort : type == ConnectorType::Hdmi;
      if (take) outputs += device_->add_output(*output);
    }
    if (pass == 2 && hdmi_) outputs += device_->add_output(*hdmi_->output);
  }
  if (outputs == 0) [[unlikely]] {
    note("no connector this unit can drive");
    FixedString<160> why;
    (void)why.assign("no display: ");
    (void)why.append(status_.view());
    status_ = why;
    return false;
  }
  if (!device_->initialize()) [[unlikely]] {
    FixedString<160> why;
    (void)why.assign("display: ");
    (void)why.append(display_error_name(device_->last_error()));
    if (device_->last_errno() != 0) {
      (void)why.append(" (");
      (void)why.append_int(device_->last_errno());
      (void)why.append(")");
    }
    if (const INvTegraDisplayOutput* output = device_->failed_output()) {
      (void)why.append(": ");
      (void)why.append(output->status());
    }
    status_ = why;
    return false;
  }
  return true;
}

void NvTegraDisplay::stop() {
  if (device_) {
    device_->shutdown();
    device_ = UniquePointer<NvTegraDisplayDevice>();
  }
  if (attached_head_) {
    const driver::PlatformReference* iommu = attached_head_->reference(driver::PlatformReferenceKind::Iommu, StringView());
    if (iommu) config_.shared->detach(*iommu);
    attached_head_ = nullptr;
  }
  hdmi_ = UniquePointer<HdmiSlot>();
  for (UniquePointer<SorSlot>& slot : sors_) {
    if (slot) slot->sor.stop();
    slot = UniquePointer<SorSlot>();
  }
  sor_count_ = 0;
  for (UniquePointer<DpauxSlot>& slot : dpaux_) {
    if (slot) slot->aux.stop();
    slot = UniquePointer<DpauxSlot>();
  }
  dpaux_count_ = 0;
  for (UniquePointer<HeadSlot>& slot : heads_) {
    if (slot && slot->syncpoint.has_value()) config_.syncpoints->free(slot->syncpoint.value());
    slot = UniquePointer<HeadSlot>();
  }
  head_count_ = 0;
  hub_ = UniquePointer<NvTegraDisplayHub>();
  dp_names_ = edp_names_ = hdmi_names_ = 0;
  if (running_) (void)status_.assign("stopped");
  running_ = false;
  suspended_ = false;
}

void NvTegraDisplay::suspend() {
  if (!running_ || suspended_) return;
  device_->suspend();
  for (UniquePointer<SorSlot>& slot : sors_) {
    if (slot) slot->sor.suspend();
  }
  if (hdmi_) hdmi_->hdmi.suspend();
  for (uint32_t pipe = kMaxHeads; pipe-- > 0;) {
    if (heads_[pipe]) heads_[pipe]->dc.suspend();
  }
  for (UniquePointer<DpauxSlot>& slot : dpaux_) {
    if (slot) slot->aux.suspend();
  }
  suspended_ = true;
}

bool NvTegraDisplay::resume() {
  if (!running_ || !suspended_) return true;
  bool ok = true;
  for (UniquePointer<DpauxSlot>& slot : dpaux_) {
    if (slot) ok &= slot->aux.resume() == 0;
  }
  for (UniquePointer<HeadSlot>& slot : heads_) {
    if (slot) ok &= slot->dc.resume() == 0;
  }
  if (hdmi_) ok &= hdmi_->hdmi.resume() == 0;
  for (UniquePointer<SorSlot>& slot : sors_) {
    if (slot) ok &= slot->sor.resume() == 0;
  }
  device_->resume();
  suspended_ = false;
  (void)status_.assign(ok ? "running (resumed)" : "running (resumed, a display block did not come back)");
  return ok;
}

}  // namespace hardware::nv_tegra
