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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayNative.hpp"

namespace hardware::vc4_display {

namespace {

constexpr DisplayMode kTvModes[2] = {
    {13500, 720, 734, 798, 858, 480, 486, 492, 525, true, false, false, false},
    {13500, 720, 732, 796, 864, 576, 581, 586, 625, true, false, false, false},
};
constexpr uint32_t kVec625Htotal = 864;

TvStandard standard_for(const DisplayMode& mode) { return mode.htotal == kVec625Htotal ? TvStandard::Pal : TvStandard::Ntsc; }

}  // namespace

const char* native_status_name(NativeStatus status) {
  switch (status) {
    case NativeStatus::Ok: return "ok";
    case NativeStatus::BadSetup: return "incomplete description";
    case NativeStatus::OutOfMemory: return "out of memory";
    case NativeStatus::HvsClock: return "HVS clock failed";
    case NativeStatus::HvsBringUp: return "HVS bring-up failed";
    case NativeStatus::BadIntc: return "interrupt controller window too small";
    case NativeStatus::NoOutputs: return "no output this unit can drive";
    case NativeStatus::NoResources: return "no clock and reset service for the outputs";
  }
  return "?";
}

// --- Start and stop

NativeStatus NativeOutputs::start() {
  if (started_) return NativeStatus::Ok;
  const NativeStatus status = bring_up();
  if (status != NativeStatus::Ok) [[unlikely]] {
    tear_down();
    return status;
  }
  last_connector_poll_us_ = setup_.time->now_us();   // (the device detects every connector after start-up itself)
  started_ = true;
  return NativeStatus::Ok;
}

NativeStatus NativeOutputs::bring_up() {
  const NativeSetup& s = setup_;
  if (!s.allocator || !s.time || !s.chip || !s.hvs || !s.hvs_device || s.pixel_valve_count > kMaxPixelValves || s.hdmi_count > 2) [[unlikely]]
    return NativeStatus::BadSetup;
  allocators::IAllocator& allocator = *s.allocator;
  const ChipInfo& chip = *s.chip;

  // Section 8 handover step 1, then the core clock maximum that HDMI needs (7.1: the HVS comes first because of it). Neither failing stops the bind.
  if (s.mailbox) {
    (void)notify_display_done(*s.mailbox);
    const Optional<uint32_t> max_core = max_core_clock(*s.mailbox);
    firmware_max_core_hz_ = max_core ? *max_core : 0;
  }

  // 7.2 step 1 / 7.3 step 1: the HVS clocks.
  clock_status_ = hvs_clocks(true);
  if (clock_status_ != driver::ResourceStatus::Ok) [[unlikely]] return NativeStatus::HvsClock;
  hvs_ = UniquePointer<Hvs>::make(allocator, *s.hvs, chip);
  lists_ = hvs_ ? UniquePointer<ChannelLists>::make(allocator, *hvs_, RetireRule::AtFlip) : UniquePointer<ChannelLists>();
  if (!hvs_ || !lists_) [[unlikely]] return NativeStatus::OutOfMemory;
  // The device builds its planes with the downstream rules (Vc4DisplayPlane.hpp), which take the downstream kernel pair.
  hvs_status_ = hvs_->bring_up(KernelSet::RaspberryPi);
  if (hvs_status_ != HvsStatus::Ok) [[unlikely]] return NativeStatus::HvsBringUp;

  // The encoders (7.1: HDMI, then VEC; DPI and DSI need a panel description, the writeback engines a user: neither is made here).
  for (uint32_t i = 0; i < s.hdmi_count; ++i) {
    const NativeSetup::HdmiSetup& h = s.hdmi[i];
    const Optional<HdmiVariant> variant = hdmi_variant(chip.chip, h.port);
    if (!variant || !h.device || h.port >= 2 || hdmi_[h.port]) [[unlikely]] continue;
    hdmi_regs_[h.port] = UniquePointer<HdmiRegs>::make(allocator, *variant);
    if (!hdmi_regs_[h.port]) [[unlikely]] return NativeStatus::OutOfMemory;
    for (uint32_t b = 1; b < reg::kHdmiBlockCount; ++b)
      if (h.blocks[b]) hdmi_regs_[h.port]->attach(static_cast<HdmiBlock>(b), *h.blocks[b]);
    if (!hdmi_regs_[h.port]->complete()) [[unlikely]] {
      hdmi_regs_[h.port] = UniquePointer<HdmiRegs>();   // a register block missing or too small: the port is not offered
      continue;
    }
    if (!s.resources) continue;   // the controller's clocks cannot be switched: counted below
    HdmiConfig config;
    config.port = h.port;
    config.max_tmds_hz = chip.hdmi_max_tmds_hz[h.port];
    config.firmware_max_core_hz = firmware_max_core_hz_;
    config.wifi_coexistence = h.wifi_coexistence;
    hdmi_[h.port] = UniquePointer<HdmiEncoder>::make(allocator, allocator, *hdmi_regs_[h.port], s.resources, *h.device, *s.time, config, h.ddc, h.hotplug);
    if (!hdmi_[h.port]) [[unlikely]] return NativeStatus::OutOfMemory;
  }
  const bool vec_possible = s.vec && s.vec_device && chip.generation != Generation::Gen6;
  if (vec_possible && s.resources) {
    vec_ = UniquePointer<Vec>::make(allocator, *s.vec, *s.resources, *s.vec_device, chip.generation);
    if (!vec_) [[unlikely]] return NativeStatus::OutOfMemory;
  }

  // The pixel valves and one CRTC per encoder each can drive (12.1).
  bool any_encoder = false;
  for (uint32_t p = 0; p < s.pixel_valve_count; ++p) {
    const NativeSetup::PixelValveSetup& pv = s.pixel_valves[p];
    if (!pv.regs || !pv.info) [[unlikely]] return NativeStatus::BadSetup;
    pixel_valves_[p] = UniquePointer<PixelValve>::make(allocator, *pv.regs, chip, *pv.info, *s.time);
    if (!pixel_valves_[p]) [[unlikely]] return NativeStatus::OutOfMemory;
    line_contexts_[p] = LineContext{this, static_cast<uint8_t>(p)};
    for (uint32_t e = 0; e < pv.info->encoder_count && output_count_ < kMaxOutputs; ++e) {
      const Encoder kind = pv.info->encoders[e].encoder;
      Output& out = outputs_[output_count_];
      const uint32_t port = kind == Encoder::Hdmi1 ? 1 : 0;
      if (kind == Encoder::Hdmi0 || kind == Encoder::Hdmi1) {
        any_encoder |= hdmi_regs_[port].get() != nullptr;
        if (!hdmi_[port]) continue;
        out.hdmi = hdmi_[port].get();
        out.encoder = out.hdmi;
        out.type = ConnectorType::Hdmi;
        (void)out.name.assign("HDMI-A-");
        (void)out.name.append_uint(port + 1);
      } else if (kind == Encoder::Vec) {
        any_encoder |= vec_possible;
        if (!vec_) continue;
        out.vec = vec_.get();
        out.encoder = out.vec;
        out.type = ConnectorType::Composite;
        (void)out.name.assign("Composite-1");
      } else {
        continue;
      }
      out.pixel_valve = static_cast<uint8_t>(p);
      out.crtc = UniquePointer<Crtc>::make(allocator, *hvs_, *pixel_valves_[p], *out.encoder);
      if (!out.crtc) [[unlikely]] return NativeStatus::OutOfMemory;
      ++output_count_;
    }
  }
  if (output_count_ == 0) [[unlikely]] return any_encoder && !s.resources ? NativeStatus::NoResources : NativeStatus::NoOutputs;

  // Section 8 step 3 (after all blocks are bound, 7.1): shut down the HDMI outputs the firmware left running.
  for (uint32_t i = 0; i < output_count_; ++i)
    if (outputs_[i].hdmi && outputs_[i].crtc->take_over_from_firmware() == Handover::ShutDown) ++handed_over_;

  // The interrupt controllers: every input masked and acknowledged, then the hotplug inputs of the HDMI ports unmasked.
  if (s.aon_intr) {
    aon_ = UniquePointer<L2Intc>::make(allocator, *s.aon_intr);
    if (!aon_) [[unlikely]] return NativeStatus::OutOfMemory;
    if (!aon_->window_ok()) [[unlikely]] return NativeStatus::BadIntc;
    aon_->quiesce();
    unmask_hotplug();
  }
  if (s.disp_intr) {
    disp_ = UniquePointer<L2Intc>::make(allocator, *s.disp_intr);
    if (!disp_) [[unlikely]] return NativeStatus::OutOfMemory;
    if (!disp_->window_ok()) [[unlikely]] return NativeStatus::BadIntc;
    disp_->quiesce();
  }

  (void)work_.start("vc4-display", &NativeOutputs::on_work, this);   // false: pumped from housekeeping()
  attach_lines();
  return NativeStatus::Ok;
}

void NativeOutputs::unmask_hotplug() {
  if (!aon_) return;
  uint32_t inputs = 0;
  for (uint32_t port = 0; port < 2; ++port) {
    if (!hdmi_[port]) continue;
    const Optional<HdmiIntcInputs> map = hdmi_intc_inputs(setup_.chip->chip, static_cast<uint8_t>(port));
    if (map) inputs |= map->hotplug_mask();
  }
  if (inputs) aon_->unmask(inputs);
}

void NativeOutputs::attach_lines() {
  driver::IInterruptLines* lines = setup_.interrupts;
  // GEN4 lines come through the BCM2835 interrupt controller, which the kernel does not drive (only GIC INTIDs are delivered): poll them.
  const bool deliverable = lines && setup_.chip->generation != Generation::Gen4;
  for (uint32_t p = 0; p < setup_.pixel_valve_count; ++p) {
    const LineSetup& line = setup_.pixel_valves[p].line;
    if (!line.present) continue;
    pv_attached_[p] = deliverable && lines->attach(line.number, line.level, line.active_high, &NativeOutputs::on_pixel_valve, &line_contexts_[p], "vc4-pv");
    attached_lines_ += pv_attached_[p];
    polled_lines_ += !pv_attached_[p];
  }
  if (setup_.hvs_line.present && setup_.chip->generation != Generation::Gen6) {
    const LineSetup& line = setup_.hvs_line;
    hvs_attached_ = deliverable && lines->attach(line.number, line.level, line.active_high, &NativeOutputs::on_hvs, this, "vc4-hvs");
    attached_lines_ += hvs_attached_;
    polled_lines_ += !hvs_attached_;
  }
  if (aon_ && setup_.aon_line.present) {
    const LineSetup& line = setup_.aon_line;
    aon_attached_ = deliverable && lines->attach(line.number, line.level, line.active_high, &NativeOutputs::on_aon, this, "vc4-aon");
    attached_lines_ += aon_attached_;
    polled_lines_ += !aon_attached_;
  }
}

void NativeOutputs::detach_lines() {
  driver::IInterruptLines* lines = setup_.interrupts;
  for (uint32_t p = 0; p < kMaxPixelValves; ++p) {
    if (pv_attached_[p]) lines->detach(setup_.pixel_valves[p].line.number, &NativeOutputs::on_pixel_valve, &line_contexts_[p]);
    pv_attached_[p] = false;
  }
  if (hvs_attached_) lines->detach(setup_.hvs_line.number, &NativeOutputs::on_hvs, this);
  if (aon_attached_) lines->detach(setup_.aon_line.number, &NativeOutputs::on_aon, this);
  hvs_attached_ = aon_attached_ = false;
  attached_lines_ = polled_lines_ = 0;
}

void NativeOutputs::stop() {
  if (!started_) return;
  {
    kernel::ScopedMutex lock(mutex_);
    disable_locked();
  }
  tear_down();
  started_ = false;
}

// Undoes bring_up() from wherever it got to, in reverse order.
void NativeOutputs::tear_down() {
  detach_lines();       // (returns only when no routine runs any more)
  work_.stop();
  if (aon_) aon_->quiesce();
  if (disp_) disp_->quiesce();
  aon_ = UniquePointer<L2Intc>();
  disp_ = UniquePointer<L2Intc>();
  for (uint32_t i = 0; i < kMaxOutputs; ++i) outputs_[i] = Output{};
  output_count_ = 0;
  vec_ = UniquePointer<Vec>();
  for (uint32_t port = 0; port < 2; ++port) {
    hdmi_[port] = UniquePointer<HdmiEncoder>();
    hdmi_regs_[port] = UniquePointer<HdmiRegs>();
  }
  for (uint32_t p = 0; p < kMaxPixelValves; ++p) pixel_valves_[p] = UniquePointer<PixelValve>();
  lists_ = UniquePointer<ChannelLists>();
  hvs_ = UniquePointer<Hvs>();
  if (hvs_clocks_on_) (void)hvs_clocks(false);
  __atomic_store_n(&vblank_pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&hvs_pending_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&aon_pending_, 0u, __ATOMIC_RELEASE);
  handed_over_ = 0;
  core_required_ = 0;
}

// GEN4 has no HVS clock in its binding; GEN5 the single unnamed one; GEN6 `core` and `disp` (sections 4 and 7). A clock the platform cannot switch
// (no resource control, or Unsupported: the firmware's clocks) is taken to run as the firmware left it.
driver::ResourceStatus NativeOutputs::hvs_clocks(bool on) {
  const Generation generation = setup_.chip->generation;
  if (generation == Generation::Gen4) return driver::ResourceStatus::Ok;
  driver::IResourceControl* resources = setup_.resources;
  const driver::PlatformDevice& device = *setup_.hvs_device;
  if (!resources) {
    hvs_clock_assumed_ = true;
    return driver::ResourceStatus::Ok;
  }
  static constexpr StringView kGen5[] = {StringView()};
  static constexpr StringView kGen6[] = {StringView("core"), StringView("disp")};
  const ArrayView<const StringView> names = generation == Generation::Gen5 ? ArrayView<const StringView>(kGen5, 1) : ArrayView<const StringView>(kGen6, 2);
  if (!on) {
    for (uint32_t i = names.size(); i-- > 0;) (void)resources->clock_disable(device, names[i]);
    hvs_clocks_on_ = false;
    return driver::ResourceStatus::Ok;
  }
  for (uint32_t i = 0; i < names.size(); ++i) {
    const driver::ResourceStatus status = resources->clock_enable(device, names[i]);
    if (status == driver::ResourceStatus::Unsupported) {
      hvs_clock_assumed_ = true;
      continue;
    }
    if (status != driver::ResourceStatus::Ok) [[unlikely]] {
      for (uint32_t j = i; j-- > 0;) (void)resources->clock_disable(device, names[j]);
      return status;
    }
  }
  hvs_clocks_on_ = true;
  return driver::ResourceStatus::Ok;
}

// --- Outputs

ConnectorType NativeOutputs::output_type(uint32_t output) const { return output < output_count_ ? outputs_[output].type : ConnectorType::Unknown; }
const char* NativeOutputs::output_name(uint32_t output) const { return output < output_count_ ? outputs_[output].name.c_str() : ""; }

bool NativeOutputs::detect(uint32_t output) {
  kernel::ScopedMutex lock(mutex_);
  if (output >= output_count_ || suspended_) [[unlikely]] return false;
  Output& out = outputs_[output];
  if (out.vec) return out.vec->connected();
  if (!out.hdmi) return false;
  const bool connected = out.hdmi->detect() == HdmiConnection::Connected;
  if (connected && out.hdmi->needs_retrain() && out.crtc->enabled()) __atomic_store_n(&retrain_, true, __ATOMIC_RELEASE);
  return connected;
}

ConstByteView NativeOutputs::edid(uint32_t output) const {
  if (output >= output_count_ || !outputs_[output].hdmi) return ConstByteView();
  return outputs_[output].hdmi->edid();
}

ArrayView<const DisplayMode> NativeOutputs::fallback_modes(uint32_t output) const {
  if (output >= output_count_) return ArrayView<const DisplayMode>();
  if (outputs_[output].vec) return ArrayView<const DisplayMode>(kTvModes, 2);
  return hdmi_fallback_modes();
}

bool NativeOutputs::check_mode(uint32_t output, DisplayMode& mode) const { return check_locked(output, mode); }

bool NativeOutputs::check_locked(uint32_t output, DisplayMode& mode) const {
  if (output >= output_count_) [[unlikely]] return false;
  const Output& out = outputs_[output];
  DisplayMode adjusted = mode;
  if (out.hdmi && out.hdmi->check(adjusted) != HdmiModeStatus::Ok) return false;
  if (out.vec && vec_check_mode(adjusted, standard_for(adjusted)) != VecStatus::Ok) return false;
  if (pixel_valves_[out.pixel_valve]->check(adjusted, out.encoder->kind()) != PvStatus::Ok) return false;
  // The HVS channel takes the size in its WIDTH/HEIGHT fields: the same limit as the largest framebuffer.
  if (adjusted.hdisplay > setup_.chip->max_fb_width || adjusted.vdisplay > setup_.chip->max_fb_height) return false;
  mode = adjusted;
  return true;
}

Optional<uint64_t> NativeOutputs::scanout_address(uint64_t physical, uint64_t bytes) const {
  const DmaWindow& window = setup_.dma;
  if (bytes == 0 || physical > window.bytes || bytes > window.bytes - physical) [[unlikely]] return {};
  return window.bus_offset + physical;
}

bool NativeOutputs::refuse(const char* what, const char* why) {
  error_.clear();
  (void)error_.append(what);
  (void)error_.append(": ");
  (void)error_.append(why);
  return false;
}

bool NativeOutputs::apply(ArrayView<const Scanout> scanouts) {
  kernel::ScopedMutex lock(mutex_);
  if (!started_ || suspended_) [[unlikely]] return refuse("apply", "not running");
  return apply_locked(scanouts);
}

bool NativeOutputs::apply_locked(ArrayView<const Scanout> scanouts) {
  const ChipInfo& chip = *setup_.chip;
  if (scanouts.empty() || scanouts.size() > kMaxOutputs || scanouts.size() > kFifoCount) [[unlikely]] return refuse("apply", "too many outputs");
  // Everything that needs no hardware first: outputs, modes, planes, the load and the core clock.
  PlanePlan plans[kFifoCount];
  DisplayMode modes[kFifoCount];
  FifoRequest requests[kFifoCount];
  uint32_t pixel_valves_used = 0, outputs_used = 0;
  PlaneLoad load;
  uint64_t fifo_loads[kFifoCount] = {};
  for (uint32_t i = 0; i < scanouts.size(); ++i) {
    const Scanout& s = scanouts[i];
    if (s.output >= output_count_ || (outputs_used & (1u << s.output))) [[unlikely]] return refuse("apply", "bad output");
    const Output& out = outputs_[s.output];
    if (pixel_valves_used & (1u << out.pixel_valve)) [[unlikely]] return refuse(out.name.c_str(), "pixel valve already in use");
    outputs_used |= 1u << s.output;
    pixel_valves_used |= 1u << out.pixel_valve;
    modes[i] = s.mode;
    if (!check_locked(s.output, modes[i])) [[unlikely]] return refuse(out.name.c_str(), "mode refused");
    CrtcGeometry geometry;
    geometry.hdisplay = modes[i].hdisplay;
    geometry.vdisplay = modes[i].vdisplay;
    const PlaneError plane = plan_plane(chip, PlaneRules::Downstream, s.plane, geometry, plans[i]);
    if (plane != PlaneError::Ok || !plans[i].visible) [[unlikely]] return refuse(out.name.c_str(), plane != PlaneError::Ok ? plane_error_name(plane) : "plane not visible");
    const PlaneLoad one = plane_load(plans[i], mode_refresh_hz(modes[i]));
    load.membus += one.membus;
    load.hvs += one.hvs;
    fifo_loads[i] = fifo_load_hz(out.encoder->kind() == Encoder::Hdmi0, modes[i].clock_khz, modes[i].hdisplay, modes[i].htotal);
    const PixelValveInfo& info = pixel_valves_[out.pixel_valve]->info();
    requests[i].hvs_output = info.hvs_output;
    requests[i].fifo_mask = info.fifo_mask;
    requests[i].change = FifoRequest::Change::Enable;
  }
  // Section 15: the GEN4 memory and HVS load; the BCM2711 core clock against the firmware's maximum.
  if (chip.generation == Generation::Gen4 && !load_acceptable(load)) [[unlikely]] return refuse("apply", "load above the HVS limits");
  uint64_t required = 0;
  if (chip.generation == Generation::Gen5) {
    required = required_core_clock(ArrayView<const uint64_t>(fifo_loads, scanouts.size()), load.hvs);
    if (firmware_max_core_hz_ != 0 && required > firmware_max_core_hz_) [[unlikely]] return refuse("apply", "needs a core clock above the firmware's maximum");
  }
  if (!assign_fifos(ArrayView<FifoRequest>(requests, scanouts.size()))) [[unlikely]] return refuse("apply", "no free FIFO");

  // Every output off (12.6), then the new set on (12.4).
  disable_locked();
  if (chip.generation == Generation::Gen5) set_core_clock(commit_core_clock(core_required_, required, firmware_max_core_hz_));
  for (uint32_t i = 0; i < scanouts.size(); ++i) {
    Output& out = outputs_[scanouts[i].output];
    const uint8_t fifo = static_cast<uint8_t>(requests[i].fifo);
    const PixelValveInfo& info = pixel_valves_[out.pixel_valve]->info();
    if (!hvs_->set_output_mux(info.hvs_output, fifo, false)) [[unlikely]] {
      disable_locked();
      return refuse(out.name.c_str(), "output mux refused");
    }
    out.fifo = fifo;   // (from here on disable_locked() takes the mux and the lists back)
    if (out.hdmi) {
      HdmiOutput output;
      // A sink without an EDID is taken to be HDMI (infoframes and the HDMI mode); one whose EDID lacks the HDMI block is DVI.
      output.hdmi_sink = out.hdmi->edid().empty() || out.hdmi->sink().hdmi;
      out.hdmi->set_output(output);
    }
    if (out.vec) out.vec->set_standard(standard_for(modes[i]));
    const CommitStatus commit = lists_->commit(fifo, ArrayView<const PlanePlan>(&plans[i], 1), modes[i].hdisplay, modes[i].vdisplay);
    if (commit != CommitStatus::Ok) [[unlikely]] {
      disable_locked();
      return refuse(out.name.c_str(), commit_status_name(commit));
    }
    const CrtcStatus crtc = out.crtc->enable(modes[i], fifo, lists_->live_head(fifo));
    if (crtc != CrtcStatus::Ok) [[unlikely]] {
      disable_locked();
      return refuse(out.name.c_str(), crtc_status_name(crtc));
    }
    out.unmask_underrun = true;
  }
  if (chip.generation == Generation::Gen5) set_core_clock(settled_core_clock(required, firmware_max_core_hz_));
  core_required_ = required;
  error_.clear();
  return true;
}

void NativeOutputs::set_core_clock(uint64_t hertz) {
  if (!setup_.resources || hertz == 0) return;
  // The HVS clock of BCM2711 (its only clock, unnamed). Unsupported: the firmware's rate stays, as it does without a resource control.
  const driver::ResourceStatus status = setup_.resources->clock_set_rate(*setup_.hvs_device, StringView(), hertz);
  if (status == driver::ResourceStatus::Unsupported) hvs_clock_assumed_ = true;
}

void NativeOutputs::disable_all() {
  kernel::ScopedMutex lock(mutex_);
  disable_locked();
}

void NativeOutputs::disable_locked() {
  for (uint32_t i = 0; i < output_count_; ++i) {
    Output& out = outputs_[i];
    if (!out.fifo) continue;
    const uint8_t fifo = *out.fifo;
    if (out.crtc->enabled()) (void)out.crtc->disable();
    lists_->release(fifo);
    (void)hvs_->set_output_mux(pixel_valves_[out.pixel_valve]->info().hvs_output, Optional<uint8_t>(), false);
    out.fifo.reset();
    out.unmask_underrun = false;
  }
}

// --- Interrupts

bool NativeOutputs::on_pixel_valve(void* context) {
  LineContext* line = static_cast<LineContext*>(context);
  NativeOutputs* self = line->self;
  if (!self->pixel_valves_[line->pixel_valve]->handle_interrupt()) return false;
  __atomic_fetch_or(&self->vblank_pending_, 1u << line->pixel_valve, __ATOMIC_ACQ_REL);
  self->work_.signal();
  return true;
}

bool NativeOutputs::on_hvs(void* context) {
  NativeOutputs* self = static_cast<NativeOutputs*>(context);
  const uint32_t status = self->hvs_->take_interrupt_status();
  if (status == 0) return false;
  __atomic_fetch_or(&self->hvs_pending_, status, __ATOMIC_ACQ_REL);
  self->work_.signal();
  return true;
}

bool NativeOutputs::on_aon(void* context) {
  NativeOutputs* self = static_cast<NativeOutputs*>(context);
  const uint32_t pending = self->aon_->take_pending();
  if (pending == 0) return false;
  __atomic_fetch_or(&self->aon_pending_, pending, __ATOMIC_ACQ_REL);
  self->work_.signal();
  return true;
}

void NativeOutputs::on_work(void* context) { static_cast<NativeOutputs*>(context)->work(); }

void NativeOutputs::work() {
  const uint32_t vblanks = __atomic_exchange_n(&vblank_pending_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t hvs_status = __atomic_exchange_n(&hvs_pending_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t aon = __atomic_exchange_n(&aon_pending_, 0u, __ATOMIC_ACQ_REL);
  kernel::ScopedMutex lock(mutex_);
  if (!hvs_) return;
  // Vblank: complete the pending flip of the CRTC's channel (10.5 steps 7, 8); after the first vblank of an enable, the underrun interrupt goes on (14).
  for (uint32_t i = 0; vblanks && i < output_count_; ++i) {
    Output& out = outputs_[i];
    if (!(vblanks & (1u << out.pixel_valve)) || !out.fifo) continue;
    (void)lists_->complete_flip(*out.fifo);
    if (out.unmask_underrun && !lists_->flip_pending(*out.fifo)) {
      hvs_->unmask_underrun(*out.fifo);
      out.unmask_underrun = false;
    }
  }
  if (hvs_status) (void)hvs_->apply_interrupt_status(hvs_status);
  for (uint32_t port = 0; aon && port < 2; ++port) {
    if (!hdmi_[port]) continue;
    const Optional<HdmiIntcInputs> map = hdmi_intc_inputs(setup_.chip->chip, static_cast<uint8_t>(port));
    if (map && hdmi_intc_events(*map, aon).hotplug) __atomic_store_n(&hotplug_, true, __ATOMIC_RELEASE);
  }
}

void NativeOutputs::run_polled_routines() {
  for (uint32_t p = 0; p < setup_.pixel_valve_count; ++p)
    if (!pv_attached_[p] && pixel_valves_[p]) (void)on_pixel_valve(&line_contexts_[p]);
  if (!hvs_attached_ && hvs_ && setup_.chip->generation != Generation::Gen6) (void)on_hvs(this);
  if (!aon_attached_ && aon_) (void)on_aon(this);
}

void NativeOutputs::housekeeping() {
  if (!started_) return;
  run_polled_routines();   // (lock-free, as from an interrupt)
  if (!work_.threaded()) (void)work_.pump();
  kernel::ScopedMutex lock(mutex_);
  if (suspended_) return;
  if (!aon_) {
    const uint64_t now = setup_.time->now_us();
    if (now - last_connector_poll_us_ >= kConnectorPollUs) {
      last_connector_poll_us_ = now;
      __atomic_store_n(&hotplug_, true, __ATOMIC_RELEASE);
    }
  }
  // 12.7 pre-configure step 2: the scrambling re-check a second after enable.
  for (uint32_t port = 0; port < 2; ++port)
    if (hdmi_[port] && hdmi_[port]->scrambling_check_pending()) hdmi_[port]->scrambling_poll();
}

// --- Suspend and resume (15)

bool NativeOutputs::suspend() {
  kernel::ScopedMutex lock(mutex_);
  if (!started_ || suspended_) return true;
  disable_locked();
  if (aon_) aon_->quiesce();
  if (disp_) disp_->quiesce();
  suspended_ = true;
  return true;
}

bool NativeOutputs::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (!started_ || !suspended_) return true;
  // The HVS may have lost its state (section 19 lists it for a hardware test): the set-up, the kernels and the COB split again.
  hvs_status_ = hvs_->resume();
  if (hvs_status_ != HvsStatus::Ok) [[unlikely]] return refuse("resume", hvs_status_name(hvs_status_));
  if (aon_) {
    aon_->quiesce();
    unmask_hotplug();
  }
  if (disp_) disp_->quiesce();
  suspended_ = false;
  return true;
}

}  // namespace hardware::vc4_display
