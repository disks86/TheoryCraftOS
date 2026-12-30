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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDisplayEngine.hpp"

namespace hardware::amd_navi4x {

using amd_display::AmdDisplayIrqKind;
using amd_display::AmdDisplayVersion;
using amd_display::ClockStatus;
using amd_display::DmubStatus;
using S = amd_display::AmdDisplayStatus;

namespace {

// DCN 4.0.1 in the discovery table (DisplayCore.md 1.1: reported as IP 4.1.0).
constexpr uint8_t kDceMajor = 4, kDceMinor = 1;
// Outbox 1 notifications taken per interrupt (each 64 bytes; the 8 KiB ring holds 128).
constexpr uint32_t kOutboxBatch = 8;

// The DCN 4.0.1 DIO registers of 7.2 steps 5 and 6 (DisplayCore.RegistersDcn4x.md, display segment 2, instance n at + n x 0x124).
constexpr uint32_t kDioSegment = 2, kDioStride = 0x124;
constexpr uint32_t kDigBeClkCntl = 0x20BB;      // DIG_BE_MODE[2:0]
constexpr uint32_t kDigBeCntl = 0x20BC;         // DIG_FE_SOURCE_SELECT[14:8]
constexpr uint32_t kDigBeEnCntl = 0x20BD;       // DIG_BE_ENABLE[0]
constexpr uint32_t kDpVidStreamCntl = 0x2122;   // DP_VID_STREAM_ENABLE[0], DP_VID_STREAM_DIS_DEFER[9:8], DP_VID_STREAM_STATUS[16]
constexpr uint32_t kDpSteerFifo = 0x2123;       // DP_STEER_FIFO_RESET[1]
constexpr uint32_t kDpDphyCntl = 0x212D;        // DPHY_FEC_ACTIVE_STATUS[6]
constexpr uint32_t kDigBeModeMask = 0x7, kDigBeEnable = 1u << 0;
constexpr uint32_t kDigFeSourceSelectShift = 8, kDigFeSourceSelectMask = 0x7Fu << 8;
constexpr uint32_t kDpVidStreamEnable = 1u << 0, kDpVidStreamDisDeferShift = 8, kDpVidStreamDisDeferMask = 3u << 8;
constexpr uint32_t kDpVidStreamStatus = 1u << 16, kDpSteerFifoReset = 1u << 1, kDphyFecActiveStatus = 1u << 6;
// 12.8 DIG_MODE codes (DIG_BE_MODE is read with them: status file): 0 DP SST, 5 DP MST.
constexpr uint32_t kDigModeDpSst = 0, kDigModeDpMst = 5;
constexpr uint64_t kDpBlankPollUs = 10, kDpBlankPolls = 10020;   // 12.9.2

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
  if (route.has_value() && route->client == kDisplayIhClient) insert_source(out, route->src_id);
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

S display_identity(const amd_core::IpEntry* dce, uint16_t pci_device, uint8_t internal_revision, DisplayIdentity* out) {
  *out = DisplayIdentity{};
  if (dce == nullptr || dce->version.major != kDceMajor || dce->version.minor != kDceMinor) [[unlikely]] return S::NotSupported;
  const amd_display::AmdDisplayIdentity identity = amd_display::amd_display_identify_by_ip(
      dce->version.major, dce->version.minor, dce->version.revision, uint16_t(amd_display::AmdGpuFamily::Gc1200), internal_revision, pci_device);
  if (identity.version != AmdDisplayVersion::Dcn401) [[unlikely]] return S::NotSupported;
  DisplayIdentity d;
  d.identity = identity;
  d.segments = amd_display::amd_display_default_segments(identity);
  // The discovery table's bases take the place of the defaults for the segments it lists (Navi4x.md 4: every base from the table).
  const uint32_t listed = dce->base_count < amd_display::kAmdDisplaySegments ? dce->base_count : amd_display::kAmdDisplaySegments;
  for (uint32_t i = 0; i < listed; ++i) {
    d.segments.base[i] = dce->base[i];
    d.segments.known[i] = true;
  }
  if (!amd_display::amd_display_resources(identity, &d.resources)) [[unlikely]] return S::NotSupported;
  *out = d;
  return S::Ok;
}

uint32_t display_hpd_a_dword(const DisplayIdentity& identity) {
  if (kDcGpioHpdASegment >= amd_display::kAmdDisplaySegments || !identity.segments.known[kDcGpioHpdASegment]) [[unlikely]] return 0;
  return identity.segments.base[kDcGpioHpdASegment] + kDcGpioHpdADword;
}

DisplayIrqSources display_irq_sources(AmdDisplayVersion version, uint32_t otgs, uint32_t hpds) {
  DisplayIrqSources out;
  for (uint32_t otg = 0; otg < otgs; ++otg) add_route(&out, version, AmdDisplayIrqKind::VUpdateNoLock, otg);
  for (uint32_t pin = 0; pin < hpds; ++pin) {
    add_route(&out, version, AmdDisplayIrqKind::Hpd, pin);
    add_route(&out, version, AmdDisplayIrqKind::HpdRx, pin);
  }
  add_route(&out, version, AmdDisplayIrqKind::DmcubOutbox1, 0);
  return out;
}

bool write_watermark_table(ByteView table, uint32_t* rows) {
  *rows = 0;
  if (table.size() < kWatermarkTableBytes) [[unlikely]] return false;
  const ByteView t = table.first(kWatermarkTableBytes);
  t.fill(0);
  constexpr uint32_t kRowBytes = 4;
  // Set A (row 0): the normal clock range. Set 1A (row 2): the dummy p-state. Sets B and 1B are unused on DCN 4.
  const uint32_t filled[2] = {0, 2};
  const WatermarkKind kinds[2] = {WatermarkKind::kClockRange, WatermarkKind::kDummyPstate};
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t row = filled[i] * kRowBytes;
    t[row + 0] = uint8_t(filled[i]);   // WmSetting
    t[row + 1] = uint8_t(kinds[i]);    // Flags
    *rows |= 1u << filled[i];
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

AmdNavi4xDisplayEngine::AmdNavi4xDisplayEngine(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayIdentity& identity,
                                               amd_display::IAmdDisplayVbios& vbios)
    : identity_(identity.identity),
      resources_(identity.resources),
      registers_(mmio, amd_display::amd_display_register_table(identity.identity.version), identity.segments),
      mmio_(mmio),
      time_(time),
      vbios_(vbios),
      bring_up_(registers_, time, identity_, vbios),
      init_(registers_, time, identity.identity.version),
      hubbub_(registers_, time, identity.identity.version),
      clocks_(registers_, time, identity.identity.version),
      smu_(mmio, time, identity.identity.version),
      interrupts_(registers_, time, identity.identity.version),
      hpd_(registers_),
      dmub_(registers_, time, identity.identity.version) {}

// ------------------------------------------------------------------------------------------------------------------- start / stop

S AmdNavi4xDisplayEngine::start(const DisplayEngineSetup& setup, DisplayEngineReport* report) {
  *report = DisplayEngineReport{};
  const bool bad = setup.links == nullptr || setup.links->count > kMaxDisplayLinks || setup.crystal_khz == 0 || setup.dentist_vco_khz == 0 ||
                   setup.dmcub_file.empty() || setup.dmub_memory.empty() || (setup.dmub_gpu_address & 0xFF) != 0 ||
                   setup.watermark_table.size() < kWatermarkTableBytes || setup.watermark_gpu_address == 0 ||
                   (!setup.psp_loaded && !setup.dmub_in_vram);
  const bool wrong_version = identity_.version != AmdDisplayVersion::Dcn401;
  if (running() || bad || wrong_version) [[unlikely]] {
    report->failed = DisplayStep::kSetup;
    report->status = running() || bad ? S::BadArgument : S::NotSupported;
    return report->status;
  }
  setup_ = setup;
  have_setup_ = true;
  suspended_ = false;
  return run(report);
}

S AmdNavi4xDisplayEngine::run(DisplayEngineReport* report) {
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
  status = bring_up(report);
  if (status != S::Ok) [[unlikely]] return fail(DisplayStep::kBringUp, status);
  report->outbox = outbox_;
  status = enable_hpd(*setup_.links, report);
  if (status != S::Ok) [[unlikely]] return fail(DisplayStep::kHpd, status);
  report_ = nullptr;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return S::Ok;
}

S AmdNavi4xDisplayEngine::start_dmub(DisplayEngineReport* report) {
  dmub_touched_ = true;
  DmubStatus status = dmub_.check_supported();
  if (status == DmubStatus::Ok) {
    amd_display::DmubStartParams params;
    params.image = &image_;
    params.layout = &layout_;
    params.memory = setup_.dmub_memory.first(layout_.total_bytes);
    params.gpu_address = setup_.dmub_gpu_address;
    params.vbios = setup_.vbios;
    params.psp_loaded = setup_.psp_loaded;
    params.fb_base = setup_.fb_base;
    params.fb_offset = setup_.fb_offset;
    params.psp_version = setup_.psp_version;
    // 8.1 step 6: the DCN 4.0.1 dGPU has no Z-states, no USB4 DPIA and none of the PHY options of the APUs and DCN31B, so no boot option
    // applies (status file).
    params.boot_options = 0;
    status = dmub_.start(params);
  }
  report->dmub = status;
  if (status != DmubStatus::Ok) [[unlikely]] return from_dmub_status(status);
  report->dmub_boot_status = dmub_.boot_status();
  report->dmub_backdoor = !setup_.psp_loaded;
  return S::Ok;
}

S AmdNavi4xDisplayEngine::enable_hpd(const DisplayLinks& links, DisplayEngineReport* report) {
  const uint32_t count = links.count < kMaxDisplayLinks ? links.count : kMaxDisplayLinks;
  for (uint32_t i = 0; i < count; ++i) {
    const DisplayLink& link = links.links[i];
    if (!link.has_hpd) continue;
    const uint32_t pin = link.transmitter.hpd;
    if (pin >= resources_.hpds || pin >= kDisplayHpdPins) [[unlikely]] return S::BadArgument;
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

void AmdNavi4xDisplayEngine::quiesce() {
  {
    kernel::ScopedMutex guard(interrupt_mutex_);
    __atomic_store_n(&running_, false, __ATOMIC_RELEASE);   // the interrupt thread stops acknowledging first
    // Best effort on the way down: a register the version lacks was never enabled, so a refusal here leaves nothing on.
    uint32_t otgs = vblank_otgs_;
    while (otgs != 0) {
      const uint32_t otg = uint32_t(__builtin_ctz(otgs));
      otgs &= otgs - 1;
      (void)interrupts_.set_enabled(AmdDisplayIrqKind::VUpdateNoLock, otg, false);
    }
    vblank_otgs_ = 0;
  }
  for (uint32_t pin = 0; pin < kDisplayHpdPins; ++pin) {
    const uint32_t bit = 1u << pin;
    if ((hpd_rx_pins_ & bit) != 0) (void)interrupts_.set_enabled(AmdDisplayIrqKind::HpdRx, pin, false);
    if ((hpd_pins_ & bit) != 0) {
      (void)interrupts_.set_enabled(AmdDisplayIrqKind::Hpd, pin, false);
      (void)hpd_.disable(pin);
    }
  }
  hpd_pins_ = hpd_rx_pins_ = 0;
  if (outbox_) (void)interrupts_.set_enabled(AmdDisplayIrqKind::DmcubOutbox1, 0, false);
  outbox_ = false;
  // 15.6: STOP_FW, then held in reset (8.1 step 2).
  if (dmub_touched_) (void)dmub_.reset();
  dmub_touched_ = false;
}

void AmdNavi4xDisplayEngine::stop() {
  quiesce();
  have_setup_ = false;
  suspended_ = false;
}

S AmdNavi4xDisplayEngine::suspend() {
  if (!running()) [[unlikely]] return S::NotSupported;
  quiesce();
  suspended_ = true;
  return S::Ok;
}

S AmdNavi4xDisplayEngine::resume(DisplayEngineReport* report) {
  *report = DisplayEngineReport{};
  if (!have_setup_ || running()) [[unlikely]] {
    report->failed = DisplayStep::kNotRunning;
    report->status = S::NotSupported;
    return S::NotSupported;
  }
  suspended_ = false;
  return run(report);
}

// ------------------------------------------------------------------------------------------------------------------- interrupts

uint32_t AmdNavi4xDisplayEngine::drain_outbox(uint32_t* hpd_notifications) {
  uint8_t batch[kOutboxBatch * amd_display::kDmubCommandBytes];
  uint32_t total = 0;
  *hpd_notifications = 0;
  // 14 "Order": on the outbox interrupt read all notifications. The ring holds at most 128, so a bounded number of batches empties it.
  for (uint32_t round = 0; round < 8192 / (kOutboxBatch * amd_display::kDmubCommandBytes); ++round) {
    uint32_t count = 0;
    if (dmub_.read_outbox1(ByteView(batch, sizeof(batch)), &count) != DmubStatus::Ok) [[unlikely]] break;
    for (uint32_t i = 0; i < count; ++i) *hpd_notifications += batch[i * amd_display::kDmubCommandBytes] == amd_display::kDmubOutDpHpdNotify;
    total += count;
    if (count < kOutboxBatch) break;
  }
  __atomic_fetch_add(&outbox_notifications_, uint64_t(total), __ATOMIC_RELAXED);
  return total;
}

Optional<AmdNavi4xDisplayEngine::Event> AmdNavi4xDisplayEngine::handle_interrupt(uint32_t client, uint32_t src_id, uint32_t ctx_id) {
  if (client != kDisplayIhClient) return {};
  kernel::ScopedMutex guard(interrupt_mutex_);
  if (!running()) return {};
  const Optional<amd_display::AmdDisplayIrq> irq = amd_display::amd_display_decode_irq(identity_.version, client, src_id, ctx_id);
  if (!irq.has_value()) [[unlikely]] return {};
  Event event;
  event.irq = *irq;
  switch (irq->kind) {
    case AmdDisplayIrqKind::Hpd: (void)interrupts_.acknowledge(AmdDisplayIrqKind::Hpd, irq->instance, &event.connected); break;
    case AmdDisplayIrqKind::HpdRx:
    case AmdDisplayIrqKind::VUpdateNoLock: (void)interrupts_.acknowledge(irq->kind, irq->instance); break;
    case AmdDisplayIrqKind::DmcubOutbox1:
      (void)interrupts_.acknowledge(irq->kind, irq->instance);
      event.notifications = drain_outbox(&event.hpd_notifications);
      break;
    default: break;   // not enabled by this engine: reported, nothing to acknowledge
  }
  return event;
}

S AmdNavi4xDisplayEngine::set_vblank(uint32_t otg, bool enable) {
  kernel::ScopedMutex guard(interrupt_mutex_);
  if (!running()) [[unlikely]] return S::NotSupported;
  if (otg >= resources_.otgs) [[unlikely]] return S::BadArgument;
  const S status = interrupts_.set_enabled(AmdDisplayIrqKind::VUpdateNoLock, otg, enable);
  if (status != S::Ok) [[unlikely]] return status;
  vblank_otgs_ = enable ? (vblank_otgs_ | 1u << otg) : (vblank_otgs_ & ~(1u << otg));
  return S::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- 7.2

S AmdNavi4xDisplayEngine::bring_up(DisplayEngineReport* report) {
  amd_display::AmdDisplayBringUpReport& r = report->bring_up;
  r = amd_display::AmdDisplayBringUpReport{};
  // 1. The clocks, then the DCCG (DCN 3.1+: SYMCLK32 sources to the reference, every DPSTREAMCLK off).
  S status = read_clocks();
  if (status != S::Ok) [[unlikely]] return status;
  bool s0i3_marker = false;   // DCN 2.1 only
  status = bring_up_.init_dccg(&s0i3_marker);
  if (status != S::Ok) [[unlikely]] return status;
  // 2. VGA, unless the VBIOS is in accelerated mode.
  if (!vbios_.accelerated_mode()) {
    status = init_.release_vga(&r.vga_released);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 3. The golden init unless the DMCUB reports its optimised init.
  amd_display::AmdDisplayInitOptions init;
  init.dccg_reference_khz = setup_.crystal_khz;
  init.seamless_boot = setup_.seamless_boot;
  if ((report->dmub_boot_status & amd_display::kDmubBootOptimizedInitDone) == 0) {
    status = bring_up_.golden_init(init.stutter_disabled);
    if (status != S::Ok) [[unlikely]] return status;
    r.golden_init = true;
  }
  // 4. The DCCG and DCHUB references.
  status = hubbub_.reference_clock(init.dccg_reference_khz, &r.init.dchub_reference_khz);
  if (status != S::Ok) [[unlikely]] return status;
  // 5, 6.
  status = init_link_encoders(&r);
  if (status == S::Ok) status = blank_dp_streams(&r);
  if (status != S::Ok) [[unlikely]] return status;
  // 7, 8.
  status = init_.allow_power_gating();
  if (status == S::Ok && !init.seamless_boot) status = init_.reset_pipes(init, &r.init);
  if (status != S::Ok) [[unlikely]] return status;
  // 9 to 11: the audio endpoints are programmed per stream when a mode is set (12.11 lists no start-up register); the board's eDP panel
  // power and ABM follow its first mode set (12.10); DCN 4.0.1 has no DMCU.
  // 12.
  status = bring_up_.power_down_dio_memories();
  if (status != S::Ok) [[unlikely]] return status;
  // 13, with the DCN 3.0+ arbiter in the same slot. The DCN 3.2+ MALL / SubVP / FAMS2 state describes the lit streams
  // (DisplayCore.Dml.md 9); none is lit at start-up and the firmware boots with FAMS2 off, so the mode set sends it.
  status = init_.enable_clock_gating();
  if (status == S::Ok && r.init.dchub_reference_khz != 0) status = hubbub_.init_arbiter(r.init.dchub_reference_khz);
  if (status != S::Ok) [[unlikely]] return status;
  // 14.
  status = send_watermark_ranges();
  if (status != S::Ok) [[unlikely]] return status;
  // 15: the outbox interrupt (the HPD pins are armed after each is enabled with its debounce).
  const bool outbox = amd_display::amd_display_irq_route(identity_.version, AmdDisplayIrqKind::DmcubOutbox1, 0).has_value();
  outbox_ = outbox;   // before the enable, so that a failure half-way is still turned off by quiesce()
  return bring_up_.enable_interrupts(0, outbox);
}

bool AmdNavi4xDisplayEngine::dio_offset(uint32_t dword, uint32_t n, uint64_t* out) const {
  const amd_display::AmdDisplaySegmentBases& segments = registers_.segments();
  if (!segments.known[kDioSegment]) [[unlikely]] return false;
  *out = (uint64_t(segments.base[kDioSegment]) + dword + uint64_t(n) * kDioStride) * 4;
  return true;
}

S AmdNavi4xDisplayEngine::init_link_encoders(amd_display::AmdDisplayBringUpReport* report) {
  amd_display::AmdVbiosTransmitter storage[kMaxDisplayLinks];
  for (const amd_display::AmdVbiosTransmitter& t : setup_.links->transmitters(storage)) {
    if (t.dig >= kDisplayPhys) [[unlikely]] return S::BadArgument;
    // Note a DIG the firmware lit before the INIT touches the PHY, so its display can be kept.
    uint64_t enable = 0, clock = 0, dphy = 0;
    if (!dio_offset(kDigBeEnCntl, t.dig, &enable) || !dio_offset(kDigBeClkCntl, t.dig, &clock) || !dio_offset(kDpDphyCntl, t.dig, &dphy)) [[unlikely]] {
      return S::MissingRegister;
    }
    if ((mmio_.read32(enable) & kDigBeEnable) != 0) {
      report->enabled_digs |= 1u << t.dig;
      const uint32_t mode = mmio_.read32(clock) & kDigBeModeMask;
      const bool dp = mode == kDigModeDpSst || mode == kDigModeDpMst;
      const bool fec = dp && (mmio_.read32(dphy) & kDphyFecActiveStatus) != 0;
      report->fec_digs |= uint32_t(fec) << t.dig;
    }
    if (!vbios_.transmitter_control(t, amd_display::AmdVbiosTransmitterAction::Init)) [[unlikely]] return S::Failed;
  }
  return S::Ok;
}

S AmdNavi4xDisplayEngine::blank_dp_streams(amd_display::AmdDisplayBringUpReport* report) {
  uint32_t digs = report->enabled_digs;
  while (digs != 0) {
    const uint32_t dig = uint32_t(__builtin_ctz(digs));
    digs &= digs - 1;
    uint64_t enable = 0, clock = 0, cntl = 0;
    if (!dio_offset(kDigBeEnCntl, dig, &enable) || !dio_offset(kDigBeClkCntl, dig, &clock) || !dio_offset(kDigBeCntl, dig, &cntl)) [[unlikely]] {
      return S::MissingRegister;
    }
    const uint32_t mode = mmio_.read32(clock) & kDigBeModeMask;
    if ((mmio_.read32(enable) & kDigBeEnable) == 0 || (mode != kDigModeDpSst && mode != kDigModeDpMst)) continue;
    const uint32_t front_ends = (mmio_.read32(cntl) & kDigFeSourceSelectMask) >> kDigFeSourceSelectShift;
    for (uint32_t se = 0; se < kDisplayPhys; ++se) {
      if ((front_ends & (1u << se)) == 0) continue;
      const S status = dp_blank(se);
      if (status != S::Ok) [[unlikely]] return status;
      report->blanked_streams |= 1u << se;
    }
  }
  return S::Ok;
}

S AmdNavi4xDisplayEngine::dp_blank(uint32_t se) {
  uint64_t stream = 0, steer = 0;
  if (!dio_offset(kDpVidStreamCntl, se, &stream) || !dio_offset(kDpSteerFifo, se, &steer)) [[unlikely]] return S::MissingRegister;
  const uint32_t value = mmio_.read32(stream);
  if ((value & kDpVidStreamEnable) == 0) return S::Ok;   // nothing to do
  // Stop at the start of the next vertical blank, then wait for the stream to stop (10 us x 10020) before resetting the steer FIFO.
  mmio_.write32(stream, (value & ~(kDpVidStreamDisDeferMask | kDpVidStreamEnable)) | (2u << kDpVidStreamDisDeferShift));
  if (!mmio_.poll32(stream, kDpVidStreamStatus, 0, time_, kDpBlankPollUs * kDpBlankPolls, kDpBlankPollUs)) [[unlikely]] return S::Timeout;
  mmio_.set_bits32(steer, kDpSteerFifoReset);
  return S::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- the clocks and step 14

S AmdNavi4xDisplayEngine::read_clocks() {
  // 7.2 step 1 / 15.1: DISPCLK and DPPCLK as DENTIST runs them (the SMU programs DENTIST from DCN 3.2; the driver reads it).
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

S AmdNavi4xDisplayEngine::send_watermark_ranges() {
  // 7.2 step 14 for the DCN 4.0.1 dGPU (15.1: the display mailbox at dwords 0x1628A / 0x16273 / 0x16274).
  auto refuse = [this](ClockStatus status) {
    if (report_ != nullptr) report_->clock = status;
    return from_clock_status(status);
  };
  uint32_t rows = 0;
  if (!write_watermark_table(setup_.watermark_table, &rows)) [[unlikely]] return refuse(ClockStatus::BadArgument);
  if (setup_.flush != nullptr) setup_.flush->flush_cpu_writes();
  ClockStatus status = smu_.send(amd_display::AmdSmuMsg::SetDramAddrHigh, uint32_t(setup_.watermark_gpu_address >> 32));
  if (status == ClockStatus::Ok) status = smu_.send(amd_display::AmdSmuMsg::SetDramAddrLow, uint32_t(setup_.watermark_gpu_address));
  if (status == ClockStatus::Ok) status = smu_.send(amd_display::AmdSmuMsg::TransferTableDram2Smu, kWatermarkTableId);
  if (status != ClockStatus::Ok) [[unlikely]] return refuse(status);
  if (report_ != nullptr) {
    report_->watermark_rows = rows;
    report_->watermarks_sent = true;
  }
  return S::Ok;
}

}  // namespace hardware::amd_navi4x
