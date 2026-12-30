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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"

namespace hardware::amd_navi2x {

using amd_display::AmdDisplayIrqKind;
using amd_display::AmdDisplayVersion;
using amd_display::ClockStatus;
using amd_display::DmubStatus;
using S = amd_display::AmdDisplayStatus;

namespace {

S from_clock_status(ClockStatus status) {
  switch (status) {
    case ClockStatus::Ok: return S::Ok;
    case ClockStatus::NotSupported: return S::NotSupported;
    case ClockStatus::MissingRegister: return S::MissingRegister;
    case ClockStatus::BadArgument: return S::BadArgument;
    case ClockStatus::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

S from_dmub_status(DmubStatus status) {
  switch (status) {
    case DmubStatus::Ok: return S::Ok;
    case DmubStatus::NotSupported: return S::NotSupported;
    case DmubStatus::MissingRegister: return S::MissingRegister;
    case DmubStatus::BadArgument: return S::BadArgument;
    case DmubStatus::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

bool discrete_dcn30(AmdDisplayVersion v) { return v == AmdDisplayVersion::Dcn30 || v == AmdDisplayVersion::Dcn302 || v == AmdDisplayVersion::Dcn303; }

void insert_source(DisplayIrqSources* out, uint8_t source) {
  uint32_t at = 0;
  while (at < out->count && out->source[at] < source) ++at;
  if (at < out->count && out->source[at] == source) return;
  if (out->count >= kMaxDisplayIrqSources) [[unlikely]] return;
  for (uint32_t i = out->count; i > at; --i) out->source[i] = out->source[i - 1];
  out->source[at] = source;
  ++out->count;
}

void add_route(DisplayIrqSources* out, AmdDisplayVersion version, AmdDisplayIrqKind kind, uint32_t instance) {
  const Optional<amd_display::AmdDisplayIrqRoute> route = amd_display::amd_display_irq_route(version, kind, instance);
  if (route.has_value()) insert_source(out, route->src_id);
}

void put16(ByteView table, uint32_t at, uint16_t value) {
  table[at] = uint8_t(value);
  table[at + 1] = uint8_t(value >> 8);
}

}  // namespace

const char* display_step_name(DisplayStep step) {
  switch (step) {
    case DisplayStep::kNone: return "none";
    case DisplayStep::kSetup: return "setup";
    case DisplayStep::kFirmware: return "DMCUB file";
    case DisplayStep::kDmub: return "DMCUB start";
    case DisplayStep::kBringUp: return "DCN bring-up";
    case DisplayStep::kHpd: return "HPD pins";
    case DisplayStep::kNotRunning: return "not started";
  }
  return "?";
}

S display_identity(const Navi2xIdentity& id, uint16_t pci_device, uint8_t internal_revision, DisplayIdentity* out) {
  *out = DisplayIdentity{};
  if (id.info == nullptr || id.dcn.major == 0) [[unlikely]] return S::NotSupported;
  // The APUs' display clocks and watermark ranges go through the APU display mailbox and another table layout (not written yet).
  if (id.info->apu) [[unlikely]] return S::NotSupported;
  const amd_display::AmdDisplayIdentity identity = amd_display::amd_display_identify_by_ip(
      id.dcn.major, id.dcn.minor, id.dcn.revision, uint16_t(id.info->family), internal_revision, pci_device);
  if (!discrete_dcn30(identity.version)) [[unlikely]] return S::NotSupported;
  DisplayIdentity d;
  d.identity = identity;
  d.segments = amd_display::amd_display_default_segments(identity);
  // The discovery table's bases take the place of the defaults for the segments it lists (4.2: from the table).
  const uint32_t listed = id.dcn_base_count < 3 ? id.dcn_base_count : 3;
  for (uint32_t i = 0; i < listed; ++i) {
    d.segments.base[i] = id.dcn_bases[i];
    d.segments.known[i] = true;
  }
  if (!amd_display::amd_display_resources(identity, &d.resources)) [[unlikely]] return S::NotSupported;
  *out = d;
  return S::Ok;
}

DisplayIrqSources display_irq_sources(AmdDisplayVersion version, uint32_t otgs, uint32_t hpds) {
  DisplayIrqSources out;
  for (uint32_t otg = 0; otg < otgs; ++otg) add_route(&out, version, AmdDisplayIrqKind::VUpdateNoLock, otg);
  for (uint32_t pin = 0; pin < hpds; ++pin) {
    add_route(&out, version, AmdDisplayIrqKind::Hpd, pin);
    add_route(&out, version, AmdDisplayIrqKind::HpdRx, pin);
  }
  add_route(&out, version, AmdDisplayIrqKind::DmcubOutbox1, 0);   // none on DCN 3.0 (the outbox interrupt is DCN 3.1+, 14)
  return out;
}

void display_watermark_sets(uint16_t min_uclk_mhz, WatermarkSet (&out)[kWatermarkSets]) {
  for (WatermarkSet& set : out) set = WatermarkSet{};
  // Set A (normal), C (dummy p-state) and D (MALL): every DCEFCLK, memory clocks from the lowest level up. Set B stays unused.
  const WatermarkKind kinds[kWatermarkSets] = {WatermarkKind::kClockRange, WatermarkKind::kClockRange, WatermarkKind::kDummyPstate,
                                               WatermarkKind::kMall};
  for (uint32_t i = 0; i < kWatermarkSets; ++i) {
    if (i == 1) continue;
    out[i].valid = true;
    out[i].kind = kinds[i];
    out[i].min_dcfclk_mhz = 0;
    out[i].max_dcfclk_mhz = 0xFFFF;
    out[i].min_uclk_mhz = min_uclk_mhz;
    out[i].max_uclk_mhz = 0xFFFF;
  }
}

bool write_watermark_table(const WatermarkSet (&sets)[kWatermarkSets], ByteView table) {
  if (table.size() < kWatermarkTableBytes) [[unlikely]] return false;
  const ByteView t = table.first(kWatermarkTableBytes);
  t.fill(0);
  constexpr uint32_t kRowBytes = 12;
  for (uint32_t i = 0; i < kWatermarkSets; ++i) {
    if (!sets[i].valid) continue;
    const uint32_t row = (kWatermarkClockDcefclk * kWatermarkSets + i) * kRowBytes;
    put16(t, row + 0, sets[i].min_dcfclk_mhz);   // MinClock
    put16(t, row + 2, sets[i].max_dcfclk_mhz);   // MaxClock
    put16(t, row + 4, sets[i].min_uclk_mhz);     // MinUclk
    put16(t, row + 6, sets[i].max_uclk_mhz);     // MaxUclk
    t[row + 8] = uint8_t(i);                     // WmSetting
    t[row + 9] = uint8_t(sets[i].kind);          // Flags
  }
  return true;
}

bool dmub_buffer_bytes(ConstByteView dmcub_file, uint32_t vbios_bytes, uint64_t* bytes) {
  *bytes = 0;
  amd_display::AmdDisplayDmubImage image;
  if (amd_display::amd_display_parse_dmub_image(dmcub_file, &image) != amd_display::AmdDisplayDmubImageError::Ok) [[unlikely]] return false;
  amd_display::AmdDisplayDmubLayout layout;
  if (!amd_display::amd_display_dmub_layout(image, vbios_bytes, &layout)) [[unlikely]] return false;
  *bytes = layout.total_bytes;
  return true;
}

AmdNavi2xDisplayEngine::AmdNavi2xDisplayEngine(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayIdentity& identity,
                                               amd_display::IAmdDisplayVbios& vbios)
    : identity_(identity.identity),
      resources_(identity.resources),
      registers_(mmio, amd_display::amd_display_register_table(identity.identity.version), identity.segments),
      bring_up_(registers_, time, identity_, vbios),
      clocks_(registers_, time, identity.identity.version),
      smu_(mmio, time, identity.identity.version),
      interrupts_(registers_, time, identity.identity.version),
      hpd_(registers_),
      dmub_(registers_, time, identity.identity.version) {}

S AmdNavi2xDisplayEngine::start(const DisplayEngineSetup& setup, DisplayEngineReport* report) {
  *report = DisplayEngineReport{};
  const bool bad = setup.links == nullptr || setup.crystal_khz == 0 || setup.dentist_vco_khz == 0 || setup.dmcub_file.empty() ||
                   setup.dmub_memory.empty() || (setup.dmub_gpu_address & 0xFF) != 0 || setup.watermark_table.size() < kWatermarkTableBytes ||
                   setup.watermark_gpu_address == 0;
  if (running() || bad || !discrete_dcn30(identity_.version)) [[unlikely]] {
    report->failed = DisplayStep::kSetup;
    report->status = running() || bad ? S::BadArgument : S::NotSupported;
    return report->status;
  }
  setup_ = setup;
  have_setup_ = true;
  suspended_ = false;
  return run(report);
}

S AmdNavi2xDisplayEngine::run(DisplayEngineReport* report) {
  *report = DisplayEngineReport{};
  report_ = report;
  auto fail = [this, report](DisplayStep step, S status) {
    report->failed = step;
    report->status = status;
    quiesce();
    report_ = nullptr;
    return status;
  };
  // 8.1: the file and the windows.
  report->image = amd_display::amd_display_parse_dmub_image(setup_.dmcub_file, &image_);
  if (report->image != amd_display::AmdDisplayDmubImageError::Ok) [[unlikely]] return fail(DisplayStep::kFirmware, S::BadArgument);
  if (setup_.vbios.size() > UINT32_MAX || !amd_display::amd_display_dmub_layout(image_, uint32_t(setup_.vbios.size()), &layout_)) [[unlikely]] {
    return fail(DisplayStep::kFirmware, S::BadArgument);
  }
  if (setup_.dmub_memory.size() < layout_.total_bytes) [[unlikely]] return fail(DisplayStep::kSetup, S::BadArgument);
  S status = start_dmub(report);
  if (status != S::Ok) [[unlikely]] return fail(DisplayStep::kDmub, status);
  // 7.2 steps 1 to 15.
  amd_display::AmdVbiosTransmitter storage[kMaxDisplayLinks];
  amd_display::AmdDisplayBringUpOptions options;
  options.init.dccg_reference_khz = setup_.crystal_khz;
  options.init.seamless_boot = setup_.seamless_boot;
  options.dmub_optimized_init = (report->dmub_boot_status & amd_display::kDmubBootOptimizedInitDone) != 0;
  options.transmitters = setup_.links->transmitters(storage);
  options.hpd_pins = 0;          // armed below, after each pin is enabled with its debounce
  options.dmub_outbox = false;   // the DMCUB outbox interrupt exists from DCN 3.1 (14)
  status = bring_up_.bring_up(options, *this, &report->bring_up);
  if (status != S::Ok) [[unlikely]] return fail(DisplayStep::kBringUp, status);
  status = enable_hpd(*setup_.links, report);
  if (status != S::Ok) [[unlikely]] return fail(DisplayStep::kHpd, status);
  report_ = nullptr;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return S::Ok;
}

S AmdNavi2xDisplayEngine::start_dmub(DisplayEngineReport* report) {
  dmub_touched_ = true;
  DmubStatus status = dmub_.check_supported();
  if (status == DmubStatus::Ok) {
    amd_display::DmubStartParams params;
    params.image = &image_;
    params.layout = &layout_;
    params.memory = setup_.dmub_memory.first(layout_.total_bytes);
    params.gpu_address = setup_.dmub_gpu_address;
    params.vbios = setup_.vbios;
    params.psp_loaded = true;   // Navi2x.md 8: the PSP loads and authenticates inst_const on every GC 10.3 chip
    params.psp_version = setup_.psp_version;
    params.boot_options = 0;    // none of the boot options of 8.1 step 6 applies to DCN 3.0 (they are DCN 3.1+ and DCN 3.5+ options)
    status = dmub_.start(params);
  }
  report->dmub = status;
  if (status != DmubStatus::Ok) [[unlikely]] return from_dmub_status(status);
  report->dmub_boot_status = dmub_.boot_status();
  return S::Ok;
}

S AmdNavi2xDisplayEngine::enable_hpd(const DisplayLinks& links, DisplayEngineReport* report) {
  const uint32_t count = links.count < kMaxDisplayLinks ? links.count : kMaxDisplayLinks;
  for (uint32_t i = 0; i < count; ++i) {
    const DisplayLink& link = links.links[i];
    if (!link.has_hpd) continue;
    const uint32_t pin = link.transmitter.hpd;
    if (pin >= resources_.hpds) [[unlikely]] return S::BadArgument;
    S status = hpd_.enable(pin, display_hpd_connector(link.connector));
    if (status != S::Ok) [[unlikely]] return status;
    hpd_pins_ |= 1u << pin;
    status = interrupts_.set_enabled(AmdDisplayIrqKind::Hpd, pin, true);
    if (status != S::Ok) [[unlikely]] return status;
    if (link.transmitter.mode == amd_display::AmdVbiosEncoderMode::DisplayPort) {
      status = interrupts_.set_enabled(AmdDisplayIrqKind::HpdRx, pin, true);
      if (status != S::Ok) [[unlikely]] return status;
      hpd_rx_pins_ |= 1u << pin;
    }
  }
  report->hpd_pins = hpd_pins_;
  return S::Ok;
}

void AmdNavi2xDisplayEngine::quiesce() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  // Best effort on the way down: a register a version lacks was never enabled, so a refusal here leaves nothing on.
  for (uint32_t otg = 0; otg < 32; ++otg) {
    if ((vblank_otgs_ & (1u << otg)) != 0) (void)interrupts_.set_enabled(AmdDisplayIrqKind::VUpdateNoLock, otg, false);
  }
  for (uint32_t pin = 0; pin < 32; ++pin) {
    const uint32_t bit = 1u << pin;
    if ((hpd_rx_pins_ & bit) != 0) (void)interrupts_.set_enabled(AmdDisplayIrqKind::HpdRx, pin, false);
    if ((hpd_pins_ & bit) != 0) {
      (void)interrupts_.set_enabled(AmdDisplayIrqKind::Hpd, pin, false);
      (void)hpd_.disable(pin);
    }
  }
  vblank_otgs_ = hpd_pins_ = hpd_rx_pins_ = 0;
  // 15.6: STOP_FW, then held in reset (8.1 step 2).
  if (dmub_touched_) (void)dmub_.reset();
  dmub_touched_ = false;
}

void AmdNavi2xDisplayEngine::stop() {
  quiesce();
  have_setup_ = false;
  suspended_ = false;
}

S AmdNavi2xDisplayEngine::suspend() {
  if (!running()) [[unlikely]] return S::NotSupported;
  quiesce();
  suspended_ = true;
  return S::Ok;
}

S AmdNavi2xDisplayEngine::resume(DisplayEngineReport* report) {
  *report = DisplayEngineReport{};
  if (!have_setup_ || running()) [[unlikely]] {
    report->failed = DisplayStep::kNotRunning;
    report->status = S::NotSupported;
    return S::NotSupported;
  }
  suspended_ = false;
  return run(report);
}

Optional<AmdNavi2xDisplayEngine::Event> AmdNavi2xDisplayEngine::handle_interrupt(uint32_t client, uint32_t src_id, uint32_t ctx_id) {
  if (!running()) return {};
  const Optional<amd_display::AmdDisplayIrq> irq = amd_display::amd_display_decode_irq(identity_.version, client, src_id, ctx_id);
  if (!irq.has_value()) return {};
  Event event;
  event.irq = *irq;
  switch (irq->kind) {
    case AmdDisplayIrqKind::Hpd: (void)interrupts_.acknowledge(AmdDisplayIrqKind::Hpd, irq->instance, &event.connected); break;
    case AmdDisplayIrqKind::HpdRx:
    case AmdDisplayIrqKind::VUpdateNoLock: (void)interrupts_.acknowledge(irq->kind, irq->instance); break;
    default: break;   // not enabled by this engine: reported, nothing to acknowledge
  }
  return event;
}

S AmdNavi2xDisplayEngine::set_vblank(uint32_t otg, bool enable) {
  if (!running()) [[unlikely]] return S::NotSupported;
  if (otg >= resources_.otgs) [[unlikely]] return S::BadArgument;
  const S status = interrupts_.set_enabled(AmdDisplayIrqKind::VUpdateNoLock, otg, enable);
  if (status != S::Ok) [[unlikely]] return status;
  vblank_otgs_ = enable ? (vblank_otgs_ | 1u << otg) : (vblank_otgs_ & ~(1u << otg));
  return S::Ok;
}

S AmdNavi2xDisplayEngine::read_clocks() {
  // 7.2 step 1 / 15.1: DISPCLK and DPPCLK as DENTIST runs them (the SMU programs DENTIST on DCN 3.0; the driver reads it).
  uint32_t dispclk = 0, dppclk = 0;
  const ClockStatus status = clocks_.read_dispclk_did(&dispclk);
  if (status != ClockStatus::Ok) [[unlikely]] {
    if (report_ != nullptr) report_->clock = status;
    return from_clock_status(status);
  }
  if (!registers_.read_field(amd_display::AmdDisplayField::DentistDispclkCntl_DentistDppclkWdivider, 0, &dppclk)) [[unlikely]] {
    if (report_ != nullptr) report_->clock = ClockStatus::MissingRegister;
    return S::MissingRegister;
  }
  if (report_ != nullptr) {
    report_->dispclk_did = dispclk;
    report_->dppclk_did = dppclk;
    // A DID outside 0x08..0x7F reads as 0 kHz: the clock is unknown, which only the report shows.
    report_->dispclk_khz = amd_display::amd_display_dentist_clock_khz(setup_.dentist_vco_khz, dispclk);
    report_->dppclk_khz = amd_display::amd_display_dentist_clock_khz(setup_.dentist_vco_khz, dppclk);
  }
  return S::Ok;
}

S AmdNavi2xDisplayEngine::init_audio() {
  // 7.2 step 9 / 12.11: every endpoint register is programmed per stream (routing, ELD, DTO, ACR) when a mode is set; nothing is
  // written at start-up.
  return S::Ok;
}

S AmdNavi2xDisplayEngine::send_watermark_ranges() {
  // 7.2 step 14 for DCN 3.0 dGPU (15.1: the DALSMC mailbox).
  auto refuse = [this](ClockStatus status) {
    if (report_ != nullptr) report_->clock = status;
    return from_clock_status(status);
  };
  uint32_t min_uclk = 0;
  ClockStatus status = smu_.dpm_frequency(amd_display::AmdPpClock::Uclk, 0, &min_uclk);
  if (status != ClockStatus::Ok) [[unlikely]] return refuse(status);
  if (min_uclk > 0xFFFF) [[unlikely]] return refuse(ClockStatus::BadArgument);
  WatermarkSet sets[kWatermarkSets];
  display_watermark_sets(uint16_t(min_uclk), sets);
  if (!write_watermark_table(sets, setup_.watermark_table)) [[unlikely]] return refuse(ClockStatus::BadArgument);
  if (setup_.flush != nullptr) setup_.flush->flush_cpu_writes();
  status = smu_.send(amd_display::AmdSmuMsg::SetDramAddrHigh, uint32_t(setup_.watermark_gpu_address >> 32));
  if (status == ClockStatus::Ok) status = smu_.send(amd_display::AmdSmuMsg::SetDramAddrLow, uint32_t(setup_.watermark_gpu_address));
  if (status == ClockStatus::Ok) status = smu_.send(amd_display::AmdSmuMsg::TransferTableDram2Smu, kWatermarkTableId);
  if (status != ClockStatus::Ok) [[unlikely]] return refuse(status);
  if (report_ != nullptr) {
    report_->min_uclk_mhz = uint16_t(min_uclk);
    for (uint32_t i = 0; i < kWatermarkSets; ++i) report_->watermark_sets |= sets[i].valid ? 1u << i : 0u;
  }
  return S::Ok;
}

S AmdNavi2xDisplayEngine::init_mall() {
  // Only called on DCN 3.2+ (DisplayCore's 7.2 slot); the discrete GC 10.3 chips are DCN 3.0.
  return S::NotSupported;
}

}  // namespace hardware::amd_navi2x
