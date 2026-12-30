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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSmuTables.hpp"

namespace hardware::amd_navi1x {

using amd_display::AmdDisplayIrqKind;
using S = amd_display::AmdDisplayStatus;
using amd_fw::SmuStatus;

namespace {

S from_clock_status(amd_display::ClockStatus status) {
  using C = amd_display::ClockStatus;
  switch (status) {
    case C::Ok: return S::Ok;
    case C::NotSupported: return S::NotSupported;
    case C::MissingRegister: return S::MissingRegister;
    case C::BadArgument: return S::BadArgument;
    case C::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

amd_display::AmdDisplayHpdConnector hpd_connector(amd_atom::AtomConnectorType type) {
  using C = amd_atom::AtomConnectorType;
  using H = amd_display::AmdDisplayHpdConnector;
  switch (type) {
    case C::HdmiA: case C::HdmiB: return H::Hdmi;
    case C::DviD: case C::DviI: return H::Dvi;
    case C::Edp: return H::Edp;
    case C::Lvds: return H::Lvds;
    default: return H::DisplayPort;
  }
}

void insert_source(DisplayIrqSources* out, uint8_t source) {
  uint32_t at = 0;
  while (at < out->count && out->source[at] < source) ++at;
  if (at < out->count && out->source[at] == source) return;
  if (out->count >= kMaxDisplayIrqSources) [[unlikely]] return;
  for (uint32_t i = out->count; i > at; --i) out->source[i] = out->source[i - 1];
  out->source[at] = source;
  ++out->count;
}

}  // namespace

const char* display_step_name(DisplayStep step) {
  switch (step) {
    case DisplayStep::kNone: return "none";
    case DisplayStep::kSetup: return "setup";
    case DisplayStep::kSmuClocks: return "SMU clocks";
    case DisplayStep::kBoundingBox: return "bounding box";
    case DisplayStep::kWatermarks: return "watermark ranges";
    case DisplayStep::kBringUp: return "DCN bring-up";
    case DisplayStep::kHpd: return "HPD pins";
  }
  return "?";
}

const char* display_start_step_name(DisplayStartStep step) {
  switch (step) {
    case DisplayStartStep::kNone: return "running";
    case DisplayStartStep::kAbsent: return "no display block";
    case DisplayStartStep::kNoVbios: return "no video BIOS";
    case DisplayStartStep::kOutOfMemory: return "out of memory";
    case DisplayStartStep::kVbios: return "video BIOS tables";
    case DisplayStartStep::kLinks: return "display object table";
    case DisplayStartStep::kEngine: return "display engine";
  }
  return "?";
}

S display_identity(const ChipInfo& chip, const IpLayout& layout, uint16_t pci_device, uint8_t internal_revision, DisplayIdentity* out) {
  *out = DisplayIdentity{};
  const BlockLayout& dcn = layout[Block::kDcn];
  if (!dcn.present || dcn.version.major != 2 || dcn.version.minor != 0) [[unlikely]] return S::NotSupported;
  (void)chip;
  const amd_display::AmdDisplayIdentity identity = amd_display::amd_display_identify_by_ip(
      dcn.version.major, dcn.version.minor, dcn.version.revision, uint16_t(amd_display::AmdGpuFamily::Nv), internal_revision, pci_device);
  if (identity.version != amd_display::AmdDisplayVersion::Dcn20 && identity.version != amd_display::AmdDisplayVersion::Dcn201) [[unlikely]] {
    return S::NotSupported;
  }
  DisplayIdentity d;
  d.identity = identity;
  d.segments = amd_display::amd_display_default_segments(identity);
  // 5.1: the discovery table's bases take the place of the defaults for the segments it lists.
  const uint32_t listed = dcn.base_count < amd_display::kAmdDisplaySegments ? dcn.base_count : amd_display::kAmdDisplaySegments;
  for (uint32_t i = 0; i < listed; ++i) {
    d.segments.base[i] = dcn.base[i];
    d.segments.known[i] = true;
  }
  *out = d;
  return S::Ok;
}

DisplayIrqSources display_irq_sources(amd_display::AmdDisplayVersion version, uint32_t otgs) {
  DisplayIrqSources out;
  const auto add = [&out, version](AmdDisplayIrqKind kind, uint32_t instance) {
    const Optional<amd_display::AmdDisplayIrqRoute> route = amd_display::amd_display_irq_route(version, kind, instance);
    if (route && route->client == kDisplayIhClient) insert_source(&out, route->src_id);
  };
  for (uint32_t otg = 0; otg < otgs; ++otg) add(AmdDisplayIrqKind::VUpdateNoLock, otg);
  for (uint32_t pin = 0; pin < kDisplayHpdPins; ++pin) {
    add(AmdDisplayIrqKind::Hpd, pin);
    add(AmdDisplayIrqKind::HpdRx, pin);
  }
  return out;
}

AmdNavi1xDisplayEngine::AmdNavi1xDisplayEngine(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayIdentity& identity,
                                               amd_display::IAmdDisplayVbios& vbios)
    : identity_(identity.identity),
      registers_(mmio, amd_display::amd_display_register_table(identity.identity.version), identity.segments),
      bring_up_(registers_, time, identity_, vbios),
      clocks_(registers_, time, identity_.version),
      interrupts_(registers_, time, identity_.version),
      hpd_(registers_),
      dmcu_(registers_, time, identity_) {
  if (!amd_display::amd_display_resources(identity_, &resources_)) [[unlikely]] resources_ = amd_display::AmdDisplayResources{};
}

// ------------------------------------------------------------------------------------------------------------------------- start / stop

bool AmdNavi1xDisplayEngine::dmcu_loaded(bool* loaded) {
  *loaded = false;
  if (amd_display::amd_display_microcontroller(identity_) != amd_display::AmdDisplayMicrocontroller::Dmcu) return true;
  amd_display::AmdDmcuState state = amd_display::AmdDmcuState::Unknown;
  if (dmcu_.state(&state) != S::Ok) [[unlikely]] return false;
  *loaded = state != amd_display::AmdDmcuState::Unloaded;
  return true;
}

S AmdNavi1xDisplayEngine::enable_hpd(const DisplayLinks& links) {
  for (uint32_t i = 0; i < links.count; ++i) {
    const DisplayLink& link = links.links[i];
    if (!link.has_hpd) continue;
    if (link.transmitter.hpd >= resources_.hpds) [[unlikely]] return S::BadArgument;
    const S status = hpd_.enable(link.transmitter.hpd, hpd_connector(link.connector));
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

S AmdNavi1xDisplayEngine::start(const DisplayEngineSetup& setup, DisplayEngineReport* report) {
  *report = DisplayEngineReport{};
  const auto fail = [report](DisplayStep step, S status) {
    if (report->failed == DisplayStep::kNone) report->failed = step;
    report->status = status;
    return status;
  };
  if (running()) [[unlikely]] return fail(DisplayStep::kSetup, S::BadArgument);
  if (setup.chip == nullptr || setup.links == nullptr || setup.crystal_khz == 0 || setup.dentist_vco_khz == 0 || resources_.otgs == 0) [[unlikely]] {
    return fail(DisplayStep::kSetup, S::BadArgument);
  }
  const DisplayLinks& links = *setup.links;
  if (links.count > kMaxDisplayLinks) [[unlikely]] return fail(DisplayStep::kSetup, S::BadArgument);
  setup_ = &setup;
  report_ = report;
  box_.reset();

  // The HPD pins before step 15 arms their interrupts on the sense they show.
  S status = enable_hpd(links);
  if (status != S::Ok) [[unlikely]] return fail(DisplayStep::kHpd, status);

  amd_display::AmdDisplayBringUpOptions options;
  options.init.dccg_reference_khz = setup.crystal_khz;
  options.init.seamless_boot = setup.seamless_boot;
  amd_display::AmdVbiosTransmitter transmitters[kMaxDisplayLinks];
  options.transmitters = links.transmitters(transmitters);
  bool dmcu = false;
  if (!dmcu_loaded(&dmcu)) [[unlikely]] return fail(DisplayStep::kSetup, S::MissingRegister);
  if (amd_display::amd_display_microcontroller(identity_) == amd_display::AmdDisplayMicrocontroller::Dmcu && !dmcu) {
    report->dmcu_unloaded = true;   // navi12_dmcu.bin is not loaded: no ABM/PSR (status file)
  }
  options.dmcu.dmcu = dmcu ? &dmcu_ : nullptr;
  options.hpd_pins = links.hpd_pins();
  status = bring_up_.bring_up(options, *this, &report->bring_up);
  setup_ = nullptr;
  report_ = nullptr;
  if (status != S::Ok) [[unlikely]] {
    stop();
    return fail(DisplayStep::kBringUp, status);
  }
  report->dmcu_running = dmcu;
  report->hpd_pins = options.hpd_pins;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return S::Ok;
}

void AmdNavi1xDisplayEngine::stop() {
  kernel::ScopedMutex guard(interrupt_mutex_);
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);   // the interrupt thread stops acknowledging first
  uint32_t otgs = __atomic_exchange_n(&vblank_otgs_, 0u, __ATOMIC_ACQ_REL);
  while (otgs != 0) {
    const uint32_t otg = static_cast<uint32_t>(__builtin_ctz(otgs));
    otgs &= otgs - 1;
    (void)interrupts_.set_enabled(AmdDisplayIrqKind::VUpdateNoLock, otg, false);
  }
  for (uint32_t pin = 0; pin < resources_.hpds && pin < kDisplayHpdPins; ++pin) {
    (void)interrupts_.set_enabled(AmdDisplayIrqKind::Hpd, pin, false);
    (void)interrupts_.set_enabled(AmdDisplayIrqKind::HpdRx, pin, false);
    (void)hpd_.disable(pin);
  }
}

// ------------------------------------------------------------------------------------------------------------------------- the hooks

S AmdNavi1xDisplayEngine::read_clocks() {
  const DisplayEngineSetup& setup = *setup_;
  DisplayEngineReport& report = *report_;
  // 15.1: DISPCLK from DENTIST's divider and the VCO.
  uint32_t did = 0;
  const S read = from_clock_status(clocks_.read_dispclk_did(&did));
  if (read != S::Ok) [[unlikely]] {
    report.failed = DisplayStep::kSmuClocks;
    return read;
  }
  report.dispclk_did = did;
  report.dispclk_khz = amd_display::amd_display_dentist_clock_khz(setup.dentist_vco_khz, did);
  // 12 step 1: the SMU's answers (none without an SMU: the default states).
  DisplaySmuClocks smu;
  if (setup.smu != nullptr) {
    const SmuStatus status = setup.smu->display_clocks(&smu);
    if (status != SmuStatus::Ok) [[unlikely]] {
      report.failed = DisplayStep::kSmuClocks;
      report.smu_status = status;
      return S::Failed;
    }
    report.smu_clocks = true;
  }
  box_ = display_bounding_box(*setup.chip, smu);
  if (!box_ && setup.chip->chip != Chip::kCyanSkillfish) [[unlikely]] {
    report.failed = DisplayStep::kBoundingBox;
    return S::Failed;
  }
  if (box_) report.box_source = box_->source;
  return S::Ok;
}

S AmdNavi1xDisplayEngine::init_audio() {
  // 12.11 programs an endpoint per stream (source select, ELD, DTO, ACR) when a display with audio is lit; the document gives no
  // start-up register, so there is nothing to do here.
  return S::Ok;
}

S AmdNavi1xDisplayEngine::send_watermark_ranges() {
  const DisplayEngineSetup& setup = *setup_;
  DisplayEngineReport& report = *report_;
  // Without an SMU (no video BIOS) or bounding box (Cyan Skillfish: no DCN 2.0.3 constants) there is no table to send; the SMU then keeps
  // its own defaults.
  if (setup.smu == nullptr || !box_) return S::Ok;
  const DisplayWatermarkRanges ranges = display_watermark_ranges(*box_);
  uint8_t table[smu::watermarks::kBytes];
  if (!display_watermark_table(ranges, ByteView(table, sizeof(table)))) [[unlikely]] {
    report.failed = DisplayStep::kWatermarks;
    return S::Failed;
  }
  const SmuStatus status = setup.smu->write_watermarks(ConstByteView(table, sizeof(table)));
  if (status != SmuStatus::Ok) [[unlikely]] {
    report.failed = DisplayStep::kWatermarks;
    report.smu_status = status;
    return S::Failed;
  }
  report.watermark_readers = ranges.readers;
  return S::Ok;
}

S AmdNavi1xDisplayEngine::init_mall() {
  return S::NotSupported;   // DCN 3.2+ only: DisplayCore never calls it for DCN 2.0
}

// ------------------------------------------------------------------------------------------------------------------------- interrupts

Optional<AmdNavi1xDisplayEngine::Event> AmdNavi1xDisplayEngine::handle_interrupt(uint32_t client, uint32_t src_id, uint32_t ctx_id) {
  if (client != kDisplayIhClient) return {};
  kernel::ScopedMutex guard(interrupt_mutex_);
  if (!running()) return {};
  const Optional<amd_display::AmdDisplayIrq> irq = amd_display::amd_display_decode_irq(identity_.version, client, src_id, ctx_id);
  if (!irq) [[unlikely]] return {};
  Event event;
  event.irq = *irq;
  if (irq->kind == AmdDisplayIrqKind::Hpd) {
    (void)interrupts_.acknowledge(irq->kind, irq->instance, &event.connected);
  } else {
    (void)interrupts_.acknowledge(irq->kind, irq->instance);
  }
  return event;
}

S AmdNavi1xDisplayEngine::set_vblank(uint32_t otg, bool enable) {
  kernel::ScopedMutex guard(interrupt_mutex_);
  if (!running() || otg >= resources_.otgs) [[unlikely]] return S::BadArgument;
  const S status = interrupts_.set_enabled(AmdDisplayIrqKind::VUpdateNoLock, otg, enable);
  if (status != S::Ok) [[unlikely]] return status;
  if (enable) __atomic_fetch_or(&vblank_otgs_, 1u << otg, __ATOMIC_ACQ_REL);
  else __atomic_fetch_and(&vblank_otgs_, ~(1u << otg), __ATOMIC_ACQ_REL);
  return S::Ok;
}

}  // namespace hardware::amd_navi1x
