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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayHub.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using namespace dc_reg;
using driver::ResourceStatus;

namespace sc = DC_CMD_STATE_CONTROL_;
namespace irq = DC_CMD_INT_POLARITY_;
namespace wo = DC_WIN_WIN_OPTIONS_;

// Registers 7.2 and 6.2 name that the generated table lacks (Tegra.md 7.2 step 3, 6.2).
inline constexpr uint32_t kNvdisplaySyncptVsyncEnable = 1u << 31;
inline constexpr uint32_t kIhubCommonMiscCtl = 0x068;           // DC_CMD_IHUB_COMMON_MISC_CTL
inline constexpr uint32_t kIhubLatencyEvent = 1u << 3;
inline constexpr uint32_t kIhubCommonDisplayFetchMeter = 0x451;  // DC_DISP_IHUB_COMMON_DISPLAY_FETCH_METER: CURS_SLOTS 15:8, WGRP_SLOTS 7:0
inline constexpr uint32_t kIhubFetchMeterOneSlot = 1u << 8 | 1u;

// The window apertures (5.4): legacy windows 0x200 words apart, nvdisplay windows 0x300.
inline constexpr uint32_t kWindowApertureBase = 0xA00;

constexpr uint32_t kWindowUf = irq::WIN_A_UF_INT | irq::WIN_B_UF_INT | irq::WIN_C_UF_INT;
constexpr uint32_t kWindowOf = irq::WIN_A_OF_INT | irq::WIN_B_OF_INT | irq::WIN_C_OF_INT;
constexpr uint32_t kDscUf = irq::DSC_TO_UF_INT | irq::DSC_BBUF_UF_INT | irq::DSC_RBUF_UF_INT | irq::DSC_OBUF_UF_INT;

// 12.2 step 11.
constexpr uint32_t kHorizontalFilter[16] = {0x00008000, 0x3e087ce1, 0x3b117ac1, 0x591b73aa, 0x57256d9a, 0x552f668b, 0x73385e8b, 0x72435583,
                                            0x714c4c8b, 0x70554393, 0x715e389b, 0x71662faa, 0x536d25ba, 0x55731bca, 0x387a11d9, 0x3c7c08f1};

// The address width the windows and the cursor take (9.3, 12.4): 32 bits on Tegra20-114, 34 from Tegra124, 40 on nvdisplay (bit 39 there is the
// sector-layout flag, so a buffer address must stay below it).
uint32_t address_bits(const tables::DcFeatures& features) {
  if (features.has_nvdisplay) return 39;
  return features.supports_block_linear ? 34 : 32;
}

bool fits(uint64_t value, uint32_t bits) { return (value >> bits) == 0; }

uint32_t low32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t high32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

}  // namespace

uint32_t NvTegraDc::sor_enable_bit(uint32_t sor) { return DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(sor); }

NvTegraDc::~NvTegraDc() {
  kernel::ScopedMutex guard(mutex_);
  detach_interrupt();
  kernel::ScopedMutex power(power_mutex_);
  if (powered_) power_down();
}

bool NvTegraDc::initialize(const Config& config) {
  if (!config.device || !config.soc || !config.registers || !config.time) [[unlikely]] return false;
  const tables::DcFeatures* features = dc_features(config.soc->soc);
  if (!features) [[unlikely]] return false;
  const uint32_t heads = features->has_nvdisplay ? kHubHeads : 2;
  if (config.pipe >= heads) [[unlikely]] return false;
  if (features->has_nvdisplay && !config.hub) [[unlikely]] return false;
  // The last window register the head reaches: window 5's 0x839 (nvdisplay) or window C's (legacy).
  const uint32_t stride = features->has_nvdisplay ? 0x300 : 0x200;
  const uint32_t last_window = features->has_nvdisplay ? kNvdisplayWindows - 1 : kLegacyWindows - 1;
  const uint64_t needed = (uint64_t{kWindowApertureBase} + stride * last_window + 0x1C0 + 0x39 + 1) * 4;
  if (config.registers->length() < needed) [[unlikely]] return false;
  if (config.syncpoint.has_value() && config.syncpoint.value() > 0xFF) [[unlikely]] return false;   // CONT_SYNCPT_VSYNC takes 8 bits of id
  config_ = config;
  features_ = features;
  initialized_ = true;
  set_status("off");
  return true;
}

// The status is written from the head's own calls and from the power paths another head runs through the hub (under power_mutex_ only), so every
// write takes status_mutex_ (a leaf: nothing else is taken while it is held).
void NvTegraDc::set_status(StringView text) {
  kernel::ScopedMutex guard(status_mutex_);
  (void)status_.assign(text);
}

FixedString<128> NvTegraDc::status_text() const {
  kernel::ScopedMutex guard(status_mutex_);
  return status_;
}

void NvTegraDc::fail(const char* step, StringView detail) {
  FixedString<128> text;
  (void)text.append("dc");
  (void)text.append_uint(config_.pipe);
  (void)text.append(": ");
  (void)text.append(step);
  if (!detail.empty()) {
    (void)text.append(" ");
    (void)text.append(detail);
  }
  set_status(text.view());
}

int NvTegraDc::power_error(const char* step, StringView name, ResourceStatus status) {
  FixedString<48> detail;
  (void)detail.append(name);
  (void)detail.append(": ");
  (void)detail.append(driver::resource_status_name(status));
  fail(step, detail.view());
  return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

// --- registers

uint32_t NvTegraDc::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraDc::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

uint32_t NvTegraDc::window_word(uint32_t window, uint32_t word) const {
  const uint32_t base = kWindowApertureBase + window * (nvdisplay() ? 0x300u : 0x200u);
  if (word >= 0x800) return base + 0x1C0 + (word - 0x800);
  if (word >= 0x700) return base + 0x180 + (word - 0x700);
  return base + (word - 0x500);
}

uint32_t NvTegraDc::window_read(uint32_t window, uint32_t word) { return read(window_word(window, word)); }

void NvTegraDc::window_write(uint32_t window, uint32_t word, uint32_t value) { write(window_word(window, word), value); }

void NvTegraDc::commit_legacy(uint32_t planes) {
  write(DC_CMD_STATE_CONTROL, planes << 8 | sc::GENERAL_UPDATE);
  (void)read(DC_CMD_STATE_CONTROL);
  write(DC_CMD_STATE_CONTROL, planes | sc::GENERAL_ACT_REQ);
  (void)read(DC_CMD_STATE_CONTROL);
}

void NvTegraDc::commit_general() { commit_legacy(0); }

bool NvTegraDc::commit_window_nvdisplay(uint32_t window) {
  driver::ITimeSource& time = *config_.time;
  const uint32_t update = sc::COMMON_UPDATE | sc::WIN_A_UPDATE << window;
  write(DC_CMD_STATE_CONTROL, update);
  // 6.2: poll until the bits read 0, 100-400 us apart, for up to 1 s.
  if (!config_.registers->poll32(uint64_t{DC_CMD_STATE_CONTROL} * 4, update, 0, time, 1'000'000, 200)) [[unlikely]] return false;
  const uint32_t activate = sc::COMMON_ACTREQ | sc::WIN_A_ACT_REQ << window;
  write(DC_CMD_STATE_CONTROL, activate);
  return config_.registers->poll32(uint64_t{DC_CMD_STATE_CONTROL} * 4, activate, 0, time, 1'000'000, 200);
}

void NvTegraDc::commit_hub() {
  write(kIhubCommonMiscCtl, read(kIhubCommonMiscCtl) & ~kIhubLatencyEvent);
  write(kIhubCommonDisplayFetchMeter, kIhubFetchMeterOneSlot);
  write(DC_CMD_STATE_CONTROL, sc::COMMON_UPDATE);
  (void)read(DC_CMD_STATE_CONTROL);
  write(DC_CMD_STATE_CONTROL, sc::COMMON_ACTREQ);
  (void)read(DC_CMD_STATE_CONTROL);
}

// --- power

int NvTegraDc::remember(Undo::Kind kind, StringView name) {
  if (undo_count_ >= kMaxUndo) [[unlikely]] {
    fail("too many power steps");
    return E::kEinval;
  }
  Undo& undo = undo_[undo_count_++];
  undo.kind = kind;
  (void)undo.name.assign(name);
  return 0;
}

int NvTegraDc::resource(ResourceCall call, StringView name, bool undescribed_ok) {
  driver::IResourceControl& r = *config_.resources;
  const driver::PlatformDevice& d = *config_.device;
  ResourceStatus status = ResourceStatus::Ok;
  const char* step = "clock";
  Undo::Kind undo = Undo::Kind::ClockOff;
  bool record = true;
  switch (call) {
    case ResourceCall::ClockOn: status = r.clock_enable(d, name); break;
    case ResourceCall::ResetRelease:
      status = r.reset_release(d, name);
      step = "reset";
      undo = Undo::Kind::ResetAssert;
      break;
    case ResourceCall::ResetAssert:
      status = r.reset_assert(d, name);
      step = "reset";
      record = false;
      break;
    case ResourceCall::PowerOn:
      status = r.power_on(d, name);
      step = "power partition";
      undo = Undo::Kind::PowerOff;
      break;
  }
  // Firmware-owned, or (the partition of a node that names no power domain) not described: as the firmware left it.
  if (status == ResourceStatus::Unsupported || (undescribed_ok && status == ResourceStatus::NotFound)) {
    left_to_firmware_ = true;
    return 0;
  }
  if (status != ResourceStatus::Ok) [[unlikely]] return power_error(step, name.empty() ? StringView("(only)") : name, status);
  return record ? remember(undo, name) : 0;
}

bool NvTegraDc::unwind(bool report) {
  bool ok = true;
  while (undo_count_ != 0) {
    const Undo& undo = undo_[--undo_count_];
    ResourceStatus status = ResourceStatus::Ok;
    switch (undo.kind) {
      case Undo::Kind::ResetAssert: status = config_.resources->reset_assert(*config_.device, undo.name.view()); break;
      case Undo::Kind::PowerOff: status = config_.resources->power_off(*config_.device, undo.name.view()); break;
      case Undo::Kind::ClockOff: status = config_.resources->clock_disable(*config_.device, undo.name.view()); break;
      case Undo::Kind::CoupledPut: config_.coupled->power_put(); break;
      case Undo::Kind::HubPut: config_.hub->put(); break;
    }
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] {
      ok = false;
      if (report) (void)power_error("power-down", undo.name.view(), status);
    }
  }
  return ok;
}

// 7.2 probe / 7.3: the hub first on nvdisplay, DC0 first for a coupled DC1, then the partition sequence (clock, reset asserted, partition on, reset
// released) where the chip has DIS/DISB and the node names its domain, else the clock and the reset.
int NvTegraDc::power_up() {
  undo_count_ = 0;
  left_to_firmware_ = config_.resources == nullptr;
  int error = 0;
  if (config_.hub) {
    error = config_.hub->get();
    if (error == 0) error = remember(Undo::Kind::HubPut, StringView());
    else (void)power_error("display hub", config_.hub->status(), ResourceStatus::Failed);
  }
  if (error == 0 && config_.coupled) {
    error = config_.coupled->power_get();
    if (error == 0) error = remember(Undo::Kind::CoupledPut, StringView());
    else fail("coupled dc0 did not power up");
  }
  if (error == 0 && config_.resources) {
    const driver::PlatformReference* domain = config_.device->reference(driver::PlatformReferenceKind::PowerDomain, StringView());
    for (uint32_t i = 0; !domain && i < config_.device->reference_count; ++i) {
      if (config_.device->references[i].kind == driver::PlatformReferenceKind::PowerDomain) domain = &config_.device->references[i];
    }
    error = resource(ResourceCall::ClockOn, "dc");
    if (features_->has_powergate) {
      // The DIS/DISB partition: the node's power domain, or the device's only one (an empty name) for a node that names none, as the
      // Tegra114-210 devicetrees do (the partition comes from the SoC there): the platform may not know it (status file).
      if (error == 0) error = resource(ResourceCall::ResetAssert, "dc");
      if (error == 0) error = resource(ResourceCall::PowerOn, domain ? domain->name.view() : StringView(), domain == nullptr);
    }
    if (error == 0) error = resource(ResourceCall::ResetRelease, "dc");
  }
  if (error != 0) [[unlikely]] {
    (void)unwind(false);
    return error;
  }
  __atomic_store_n(&reset_done_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  return 0;
}

void NvTegraDc::power_down() {
  const bool ok = unwind(true);
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  if (ok && !__atomic_load_n(&enabled_, __ATOMIC_ACQUIRE)) set_status("off");
}

int NvTegraDc::power_get() {
  kernel::ScopedMutex guard(power_mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (power_users_ == 0) {
    const int error = power_up();
    if (error != 0) [[unlikely]] return error;
  }
  ++power_users_;
  return 0;
}

void NvTegraDc::power_put() {
  kernel::ScopedMutex guard(power_mutex_);
  if (power_users_ == 0) [[unlikely]] return;
  if (--power_users_ == 0 && powered_) power_down();
}

// --- interrupts (14.2)

bool NvTegraDc::interrupt_routine(void* context) { return static_cast<NvTegraDc*>(context)->service(); }

bool NvTegraDc::service() {
  const uint32_t status = read(DC_CMD_INT_STATUS);
  if (status == 0 || status == 0xFFFFFFFFu) return false;   // not this head's, or the head lost its power
  write(DC_CMD_INT_STATUS, status);                         // write-1-to-clear
  NvTegraDcCounters& c = counters_;
  __atomic_fetch_add(&c.interrupts, 1, __ATOMIC_RELAXED);
  if (status & irq::FRAME_END_INT) __atomic_fetch_add(&c.frames, 1, __ATOMIC_RELEASE);
  if (status & irq::VBLANK_INT) __atomic_fetch_add(&c.vblanks, 1, __ATOMIC_RELEASE);
  for (uint32_t w = 0; w < kLegacyWindows; ++w) {
    if (status & (irq::WIN_A_UF_INT << w)) __atomic_fetch_add(&c.window_underflows[w], 1, __ATOMIC_RELAXED);
    if (status & (irq::WIN_A_OF_INT << w)) __atomic_fetch_add(&c.window_overflows[w], 1, __ATOMIC_RELAXED);
  }
  if (nvdisplay() && (status & irq::HEAD_UF_INT)) __atomic_fetch_add(&c.head_underflows, 1, __ATOMIC_RELAXED);
  return true;
}

void NvTegraDc::poll() {
  if (!__atomic_load_n(&enabled_, __ATOMIC_ACQUIRE) || attached_) return;
  kernel::ScopedMutex guard(mutex_);
  if (enabled_ && !attached_) (void)service();
}

void NvTegraDc::attach_interrupt() {
  if (attached_ || !config_.interrupts || !config_.has_interrupt) return;
  attached_ = config_.interrupts->attach(config_.interrupt_number, config_.interrupt_level, config_.interrupt_active_high, &interrupt_routine, this, "tegra-dc");
}

void NvTegraDc::detach_interrupt() {
  if (!attached_) return;
  config_.interrupts->detach(config_.interrupt_number, &interrupt_routine, this);
  attached_ = false;
}

void NvTegraDc::program_interrupts() {
  if (!nvdisplay()) {
    namespace mp = DC_DISP_DISP_MEM_HIGH_PRIORITY_;
    write(DC_CMD_INT_TYPE, kWindowUf | kWindowOf);
    write(DC_CMD_INT_POLARITY, kWindowUf | kWindowOf);
    write(DC_DISP_DISP_MEM_HIGH_PRIORITY,
          mp::CURSOR_THRESHOLD(0) | mp::WINDOW_A_THRESHOLD(0x20) | mp::WINDOW_B_THRESHOLD(0x20) | mp::WINDOW_C_THRESHOLD(0x20));
    // (built with the same THRESHOLD field macros, so the 1 lands in the low bit of each DELAY field: 7.2 step 4)
    write(DC_DISP_DISP_MEM_HIGH_PRIORITY_TIMER, mp::CURSOR_THRESHOLD(0) | mp::WINDOW_A_THRESHOLD(1) | mp::WINDOW_B_THRESHOLD(1) | mp::WINDOW_C_THRESHOLD(1));
    write(DC_CMD_INT_ENABLE, irq::VBLANK_INT | kWindowUf | kWindowOf);
    write(DC_CMD_INT_MASK, kWindowUf | kWindowOf | (vblank_events_ ? irq::VBLANK_INT : 0));
    return;
  }
  write(DC_CMD_INT_TYPE, kDscUf);
  write(DC_CMD_INT_POLARITY, kDscUf | irq::SD3_BUCKET_WALK_DONE_INT | irq::HEAD_UF_INT | irq::MSF_INT | irq::REG_TMOUT_INT | irq::REGION_CRC_INT |
                                 irq::V_PULSE2_INT | irq::V_PULSE3_INT | irq::VBLANK_INT | irq::FRAME_END_INT);
  write(DC_CMD_INT_ENABLE, irq::SD3_BUCKET_WALK_DONE_INT | irq::HEAD_UF_INT | irq::VBLANK_INT | irq::FRAME_END_INT);
  write(DC_CMD_INT_MASK, irq::HEAD_UF_INT | irq::REG_TMOUT_INT | irq::FRAME_END_INT | (vblank_events_ ? irq::VBLANK_INT : 0));
  write(DC_CMD_STATE_ACCESS, DC_CMD_STATE_ACCESS_::READ_MUX);
}

void NvTegraDc::set_vblank_events(bool on) {
  kernel::ScopedMutex guard(mutex_);
  vblank_events_ = on;
  if (!enabled_) return;
  const uint32_t mask = read(DC_CMD_INT_MASK);
  write(DC_CMD_INT_MASK, on ? mask | irq::VBLANK_INT : mask & ~irq::VBLANK_INT);
}

bool NvTegraDc::wait_vblank(uint64_t timeout_us) {
  const uint64_t start = vblanks();
  return driver::IRegisterSpace::poll(*config_.time, timeout_us, 1000, [&] {
    poll();
    return vblanks() != start;
  });
}

// --- the CRTC (7.2)

int NvTegraDc::apply_clock(const NvTegraDcClock& clock) {
  if (!config_.resources) return 0;
  const driver::PlatformDevice& d = *config_.device;
  if (clock.parent_hz != 0) {
    const ResourceStatus status = config_.resources->clock_set_rate(d, "parent", clock.parent_hz);
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] return power_error("clock rate", "parent", status);
  }
  if (clock.dc_hz != 0) {
    const ResourceStatus status = config_.resources->clock_set_rate(d, "dc", clock.dc_hz);
    if (status != ResourceStatus::Ok && status != ResourceStatus::Unsupported) [[unlikely]] return power_error("clock rate", "dc", status);
  }
  return 0;
}

int NvTegraDc::program_crtc() {
  const Optional<NvTegraTimings> timings = mode_timings(mode_);
  if (!timings.has_value()) [[unlikely]] return E::kEinval;
  // 3. the vsync syncpoint
  if (config_.syncpoint.has_value()) {
    write(DC_CMD_GENERAL_INCR_SYNCPT_CNTRL, DC_CMD_GENERAL_INCR_SYNCPT_CNTRL_::SYNCPT_CNTRL_NO_STALL);
    const uint32_t enable = nvdisplay() ? kNvdisplaySyncptVsyncEnable : DC_CMD_CONT_SYNCPT_VSYNC_::SYNCPT_VSYNC_ENABLE;
    write(DC_CMD_CONT_SYNCPT_VSYNC, enable | config_.syncpoint.value());
  }
  // 4. interrupts and memory priority
  program_interrupts();
  // 5. background
  if (features_->supports_background_color) write(DC_DISP_BLEND_BACKGROUND_COLOR, 0);
  else write(DC_DISP_BORDER_COLOR, 0);
  if (!nvdisplay()) {
    // 6. the shift clock divider (pixel clock = dc clock * 2 / (div + 2))
    write(DC_DISP_DISP_CLOCK_CONTROL, DC_DISP_DISP_CLOCK_CONTROL_::SHIFT_CLK_DIVIDER(clock_.shift_divider) | DC_DISP_DISP_CLOCK_CONTROL_::PIXEL_CLK_DIVIDER_PCD1);
    // 7. legacy timing options first
    write(DC_DISP_DISP_TIMING_OPTIONS, 0);
    write(DC_DISP_REF_TO_SYNC, 1u << 16 | 1u);
  }
  write(DC_DISP_SYNC_WIDTH, timings.value().sync_width);
  write(DC_DISP_BACK_PORCH, timings.value().back_porch);
  write(DC_DISP_FRONT_PORCH, timings.value().front_porch);
  write(DC_DISP_ACTIVE, timings.value().active);
  // 8. interlace off
  if (features_->supports_interlacing) write(DC_DISP_INTERLACE_CONTROL, read(DC_DISP_INTERLACE_CONTROL) & ~DC_DISP_INTERLACE_CONTROL_::INTERLACE_ENABLE);
  // 9. continuous display
  const uint32_t command = read(DC_CMD_DISPLAY_COMMAND) & ~DC_CMD_DISPLAY_COMMAND_::DISP_CTRL_MODE_MASK;
  write(DC_CMD_DISPLAY_COMMAND, command | DC_CMD_DISPLAY_COMMAND_::DISP_CTRL_MODE_C_DISPLAY);
  namespace pc = DC_CMD_DISPLAY_POWER_CONTROL_;
  constexpr uint32_t kPins = pc::PW0_ENABLE | pc::PW1_ENABLE | pc::PW2_ENABLE | pc::PW3_ENABLE | pc::PW4_ENABLE | pc::PM0_ENABLE | pc::PM1_ENABLE;
  // 10. pin and PWM power (legacy)
  if (!nvdisplay()) write(DC_CMD_DISPLAY_POWER_CONTROL, read(DC_CMD_DISPLAY_POWER_CONTROL) | kPins);
  // 11. underflowing pixels red (nvdisplay)
  if (nvdisplay()) write(DC_COM_RG_UNDERFLOW, DC_COM_RG_UNDERFLOW_::UNDERFLOW_MODE_RED | DC_COM_RG_UNDERFLOW_::UNDERFLOW_REPORT_ENABLE);
  // 12. RGB only
  if (output_ == NvTegraDcOutput::Rgb) {
    write(DC_DISP_SHIFT_CLOCK_OPTIONS, DC_DISP_SHIFT_CLOCK_OPTIONS_::SC0_H_QUALIFIER_NONE | DC_DISP_SHIFT_CLOCK_OPTIONS_::SC1_H_QUALIFIER_NONE);
  }
  // 13. commit
  commit_general();
  return 0;
}

int NvTegraDc::enable(const NvTegraMode& mode, const NvTegraDcClock& clock, NvTegraDcOutput output) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (enabled_ || sleeping_) [[unlikely]] return E::kEbusy;
  // Interlaced modes: 7.2 only switches interlacing off (step 8); the field timing registers are not described, so such a mode is refused (status file).
  if (mode.interlaced || !mode_timings(mode).has_value() || mode.clock_khz == 0) [[unlikely]] {
    fail("mode not supported");
    return E::kEinval;
  }
  if (!nvdisplay() && clock.shift_divider > 0xFF) [[unlikely]] return E::kEinval;
  // nvdisplay heads have no RGB pins (3.4): the RGB steps' words are head registers of their own there (0x431 is CORE_HEAD_SET_CONTROL_OUTPUT_LUT).
  if (nvdisplay() && output == NvTegraDcOutput::Rgb) [[unlikely]] return E::kEinval;
  mode_ = mode;
  clock_ = clock;
  output_ = output;
  int error = apply_clock(clock);   // 1. clock parent and rate, before the head comes out of reset
  if (error != 0) [[unlikely]] return error;
  error = power_get();              // 2. resume
  if (error != 0) [[unlikely]] return error;
  error = program_crtc();
  if (error != 0) [[unlikely]] {
    power_put();
    return error;
  }
  attach_interrupt();
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  set_status(left_to_firmware_ ? "running, power left to the firmware" : "running");
  return 0;
}

// The CRTC disable of 7.2 on the hardware: every window and the cursor off, DISP_CTRL_MODE to STOP (polled through the active copy), the RGB pins off.
int NvTegraDc::stop_crtc() {
  int result = 0;
  for (uint32_t w = 0; w < windows(); ++w) {
    WindowState& ws = windows_[w];
    if (!ws.assigned && !(ws.enabled && !nvdisplay())) continue;
    window_write(w, DC_WIN_WIN_OPTIONS, window_read(w, DC_WIN_WIN_OPTIONS) & ~wo::WIN_ENABLE);
    if (nvdisplay()) {
      if (!commit_window_nvdisplay(w)) [[unlikely]] result = E::kEtimedout;
      const int released = release_window(w);
      if (released != 0) [[unlikely]] result = released;
    } else {
      commit_legacy(sc::WIN_A_ACT_REQ << w);
    }
  }
  if (cursor_enabled_) {
    write(DC_DISP_DISP_WIN_OPTIONS, read(DC_DISP_DISP_WIN_OPTIONS) & ~DC_DISP_DISP_WIN_OPTIONS_::CURSOR_ENABLE);
    commit_legacy(sc::CURSOR_ACT_REQ);
  }
  // DISP_CTRL_MODE through the active copy.
  const uint32_t access = read(DC_CMD_STATE_ACCESS);
  auto read_active = [&](uint32_t word) {
    write(DC_CMD_STATE_ACCESS, access | DC_CMD_STATE_ACCESS_::READ_MUX);
    const uint32_t value = read(word);
    write(DC_CMD_STATE_ACCESS, access);
    return value;
  };
  if ((read_active(DC_CMD_DISPLAY_COMMAND) & DC_CMD_DISPLAY_COMMAND_::DISP_CTRL_MODE_MASK) != 0) {
    write(DC_CMD_DISPLAY_COMMAND, read(DC_CMD_DISPLAY_COMMAND) & ~DC_CMD_DISPLAY_COMMAND_::DISP_CTRL_MODE_MASK);
    commit_general();
    const bool stopped = driver::IRegisterSpace::poll(*config_.time, 100'000, 1500, [&] {
      return (read_active(DC_CMD_DISPLAY_COMMAND) & DC_CMD_DISPLAY_COMMAND_::DISP_CTRL_MODE_MASK) == 0;
    });
    if (!stopped) [[unlikely]] {
      fail("did not stop within 100 ms");
      result = E::kEtimedout;
    }
  }
  if (output_ == NvTegraDcOutput::Rgb && !nvdisplay()) {
    namespace pc = DC_CMD_DISPLAY_POWER_CONTROL_;
    constexpr uint32_t kPins = pc::PW0_ENABLE | pc::PW1_ENABLE | pc::PW2_ENABLE | pc::PW3_ENABLE | pc::PW4_ENABLE | pc::PM0_ENABLE | pc::PM1_ENABLE;
    write(DC_CMD_DISPLAY_POWER_CONTROL, read(DC_CMD_DISPLAY_POWER_CONTROL) & ~kPins);
  }
  return result;
}

int NvTegraDc::disable() {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) return 0;
  const int result = stop_crtc();
  for (WindowState& ws : windows_) ws.enabled = false;
  cursor_enabled_ = false;
  lut_ = 0;
  detach_interrupt();
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);
  power_put();   // then the head is suspended: reset, partition, clock
  if (result == 0) set_status("off");
  return result;
}

void NvTegraDc::suspend() {
  kernel::ScopedMutex guard(mutex_);
  sleeping_ = true;
  resume_enabled_ = enabled_;
  if (!enabled_) return;
  (void)stop_crtc();   // (the windows' and the cursor's state is kept for resume())
  detach_interrupt();
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);
  power_put();
  set_status("suspended");
}

int NvTegraDc::resume() {
  kernel::ScopedMutex guard(mutex_);
  sleeping_ = false;
  if (!resume_enabled_) return 0;
  resume_enabled_ = false;
  int error = apply_clock(clock_);
  if (error == 0) error = power_get();
  if (error != 0) [[unlikely]] return error;
  error = program_crtc();
  if (error != 0) [[unlikely]] {
    power_put();
    return error;
  }
  attach_interrupt();
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  for (uint32_t w = 0; w < windows() && error == 0; ++w) {
    if (!windows_[w].enabled) continue;
    error = nvdisplay() ? program_window_nvdisplay(w) : program_window_legacy(w);
  }
  if (error == 0 && cursor_enabled_) error = program_cursor();
  if (error == 0 && lut_ != 0) {
    namespace lc = DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT_;
    write(DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE, low32(lut_));
    write(DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE_HI, high32(lut_));
    write(DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT, lc::OUTPUT_LUT_MODE_INTERPOLATE | lc::OUTPUT_LUT_SIZE_SIZE_1025);
    write(DC_DISP_DISP_COLOR_CONTROL, read(DC_DISP_DISP_COLOR_CONTROL) | DC_DISP_DISP_COLOR_CONTROL_::CMU_ENABLE_ENABLE);
    commit_general();
  }
  set_status(error == 0 ? "running (resumed)" : "running (resumed, a plane could not be restored)");
  return error;
}

// --- windows

int NvTegraDc::check_plane(uint32_t window, const NvTegraPlane& p, NvTegraWindowFormat* format) const {
  if (window >= windows()) [[unlikely]] return E::kEinval;
  // Legacy window A is the primary plane (primary formats); the others and every nvdisplay window take the overlay or shared list (12.1).
  const ArrayView<const uint32_t> list = !nvdisplay() && window == 0 ? dc_primary_formats(*features_) : dc_overlay_formats(*features_);
  bool listed = false;
  for (uint32_t fourcc : list) listed |= fourcc == p.fourcc;
  const Optional<NvTegraWindowFormat> f = window_format(p.fourcc, *features_);
  if (!listed || !f.has_value()) [[unlikely]] return E::kEinval;
  if (!dc_window_takes_modifier(*features_, p.modifier) || !tiling_of_modifier(p.modifier, *config_.soc).has_value()) [[unlikely]] return E::kEinval;
  const NvTegraWindowFormat& fm = f.value();
  if (p.src_w == 0 || p.src_h == 0 || p.dst_w == 0 || p.dst_h == 0) [[unlikely]] return E::kEinval;
  // Field widths: POSITION and SIZE 13 bits each, PRESCALED_SIZE 15 (horizontal, in bytes) and 13 bits.
  constexpr uint32_t k13 = 0x1FFF;
  if (p.dst_x > k13 || p.dst_y > k13 || p.dst_w > k13 || p.dst_h > k13 || p.src_h > k13) [[unlikely]] return E::kEinval;
  if (p.src_w > 0x7FFF / fm.bpp) [[unlikely]] return E::kEinval;
  // The window lies inside the active area of the mode.
  if (p.dst_x >= mode_.hdisplay || p.dst_w > mode_.hdisplay - p.dst_x) [[unlikely]] return E::kEinval;
  if (p.dst_y >= mode_.vdisplay || p.dst_h > mode_.vdisplay - p.dst_y) [[unlikely]] return E::kEinval;
  const uint32_t address_width = address_bits(*features_);
  for (uint32_t i = 0; i < fm.planes; ++i) {
    if (p.pitch[i] == 0 || p.pitch[i] % features_->pitch_align != 0) [[unlikely]] return E::kEinval;
    if (!fits(p.address[i], address_width)) [[unlikely]] return E::kEinval;
  }
  // Pitches: LINE_STRIDE holds two 16-bit halves for planar formats; nvdisplay PLANAR_STORAGE holds pitch >> 6 in 13 bits.
  if (fm.planes > 1 && (p.pitch[0] > 0xFFFF || p.pitch[1] > 0xFFFF)) [[unlikely]] return E::kEinval;
  if (nvdisplay()) {
    for (uint32_t i = 0; i < fm.planes; ++i) {
      if ((p.pitch[i] >> 6) > 0x1FFF) [[unlikely]] return E::kEinval;
    }
  }
  // nvdisplay phase increments are 8.24 in 32 bits: a downscale of 256 or more does not fit.
  if (nvdisplay() && (p.src_w / 256 >= p.dst_w || p.src_h / 256 >= p.dst_h)) [[unlikely]] return E::kEinval;
  // The source rectangle's start (CROPPED_POINT, the offsets).
  if ((p.src_x >> 16) > 0xFFFF || (p.src_y >> 16) > 0xFFFF) [[unlikely]] return E::kEinval;
  *format = fm;
  return 0;
}

int NvTegraDc::program_window_legacy(uint32_t w) {
  const NvTegraPlane& p = windows_[w].plane;
  const NvTegraWindowFormat& fm = windows_[w].format;
  const NvTegraTiling tiling = tiling_of_modifier(p.modifier, *config_.soc).value_or(NvTegraTiling());
  const uint32_t src_x = p.src_x >> 16, src_y = p.src_y >> 16;
  // 1, 2
  window_write(w, DC_WIN_COLOR_DEPTH, fm.color_depth);
  window_write(w, DC_WIN_BYTE_SWAP, fm.byte_swap);
  window_write(w, DC_WIN_POSITION, DC_WIN_POSITION_::V_POSITION(p.dst_y) | DC_WIN_POSITION_::H_POSITION(p.dst_x));
  window_write(w, DC_WIN_SIZE, DC_WIN_SIZE_::V_SIZE(p.dst_h) | DC_WIN_SIZE_::H_SIZE(p.dst_w));
  // 3: offsets, with the reflections
  uint32_t h_offset = src_x * fm.bpp;
  uint32_t v_offset = src_y;
  if (p.reflect_x) h_offset += (p.src_w - 1) * fm.bpp;
  if (p.reflect_y) v_offset += p.src_h - 1;
  // 4
  window_write(w, DC_WIN_PRESCALED_SIZE, DC_WIN_PRESCALED_SIZE_::V_PRESCALED_SIZE(p.src_h) | DC_WIN_PRESCALED_SIZE_::H_PRESCALED_SIZE(p.src_w * fm.bpp));
  // 5, 6: DDA
  const uint32_t h_dda = dda_increment(p.src_w, p.dst_w, fm.dda_bpp, false);
  const uint32_t v_dda = dda_increment(p.src_h, p.dst_h, fm.dda_bpp, true);
  window_write(w, DC_WIN_DDA_INC, DC_WIN_DDA_INC_::V_DDA_INC(v_dda) | DC_WIN_DDA_INC_::H_DDA_INC(h_dda));
  window_write(w, DC_WIN_H_INITIAL_DDA, (p.src_x & 0xFFFF) >> 4);
  window_write(w, DC_WIN_V_INITIAL_DDA, (p.src_y & 0xFFFF) >> 4);
  // 7
  window_write(w, DC_WIN_UV_BUF_STRIDE, 0);
  window_write(w, DC_WIN_BUF_STRIDE, 0);
  // 8: addresses (the HI words from Tegra124, 9.3)
  window_write(w, DC_WINBUF_START_ADDR, low32(p.address[0]));
  if (features_->supports_block_linear) window_write(w, DC_WINBUF_START_ADDR_HI, high32(p.address[0]));
  if (fm.planes > 1) {
    window_write(w, DC_WINBUF_START_ADDR_U, low32(p.address[1]));
    if (features_->supports_block_linear) window_write(w, DC_WINBUF_START_ADDR_HI_U, high32(p.address[1]));
    if (fm.planes > 2) {
      window_write(w, DC_WINBUF_START_ADDR_V, low32(p.address[2]));
      if (features_->supports_block_linear) window_write(w, DC_WINBUF_START_ADDR_HI_V, high32(p.address[2]));
    }
    window_write(w, DC_WIN_LINE_STRIDE, p.pitch[1] << 16 | p.pitch[0]);
  } else {
    window_write(w, DC_WIN_LINE_STRIDE, p.pitch[0]);
  }
  // 9
  window_write(w, DC_WINBUF_ADDR_H_OFFSET, h_offset);
  window_write(w, DC_WINBUF_ADDR_V_OFFSET, v_offset);
  // 10: tiling
  if (features_->supports_block_linear) {
    namespace sk = DC_WINBUF_SURFACE_KIND_;
    uint32_t kind = sk::DC_WINBUF_SURFACE_KIND_PITCH;
    if (tiling.mode == NvTegraTilingMode::Tiled) kind = sk::DC_WINBUF_SURFACE_KIND_TILED;
    if (tiling.mode == NvTegraTilingMode::Block) kind = sk::DC_WINBUF_SURFACE_KIND_BLOCK | sk::DC_WINBUF_SURFACE_KIND_BLOCK_HEIGHT(tiling.value);
    window_write(w, DC_WINBUF_SURFACE_KIND, kind);
  } else {
    namespace am = DC_WIN_BUFFER_ADDR_MODE_;
    const bool tiled = tiling.mode == NvTegraTilingMode::Tiled;
    window_write(w, DC_WIN_BUFFER_ADDR_MODE, tiled ? am::DC_WIN_BUFFER_ADDR_MODE_TILE | am::DC_WIN_BUFFER_ADDR_MODE_TILE_UV
                                                   : am::DC_WIN_BUFFER_ADDR_MODE_LINEAR | am::DC_WIN_BUFFER_ADDR_MODE_LINEAR_UV);
  }
  // 11: options
  uint32_t options = wo::WIN_ENABLE;
  if (fm.yuv) {
    options |= wo::CSC_ENABLE;
    window_write(w, DC_WIN_CSC_YOF, 0x00F0);
    window_write(w, DC_WIN_CSC_KYRGB, 0x012A);
    window_write(w, DC_WIN_CSC_KUR, 0);
    window_write(w, DC_WIN_CSC_KVR, 0x0198);
    window_write(w, DC_WIN_CSC_KUG, 0x039B);
    window_write(w, DC_WIN_CSC_KVG, 0x032F);
    window_write(w, DC_WIN_CSC_KUB, 0x0204);
    window_write(w, DC_WIN_CSC_KVB, 0);
  } else if (fm.bpp < 3) {
    options |= wo::COLOR_EXPAND;
  }
  if (p.reflect_x) options |= wo::H_DIRECTION;
  if (p.reflect_y) options |= wo::V_DIRECTION;
  const bool no_filters = w == 0 && features_->has_win_a_without_filters;
  if (p.src_w != p.dst_w && !no_filters) {
    options |= wo::H_FILTER;
    for (uint32_t i = 0; i < 16; ++i) window_write(w, DC_WIN_H_FILTER_P(i), kHorizontalFilter[i]);
  }
  if (p.src_h != p.dst_h && !no_filters && !(w == 2 && features_->has_win_c_without_vert_filter)) {
    options |= wo::V_FILTER;
    for (uint32_t i = 0; i < 16; ++i) window_write(w, DC_WIN_V_FILTER_P(i), 128 - 8 * i);
  }
  window_write(w, DC_WIN_WIN_OPTIONS, options);
  // 12: blending, 13: commit
  uint32_t planes = sc::WIN_A_ACT_REQ << w;
  if (features_->has_legacy_blending) {
    program_legacy_blending(&planes);
  } else {
    const NvTegraBlend blend = new_blend(p.zpos);
    window_write(w, DC_WIN_BLEND_MATCH_SELECT, blend.match_select);
    window_write(w, DC_WIN_BLEND_NOMATCH_SELECT, blend.nomatch_select);
    window_write(w, DC_WIN_BLEND_LAYER_CONTROL, blend.layer_control);
  }
  commit_legacy(planes);
  return 0;
}

// 12.3 legacy: the blend words depend on every window, so each enabled window gets its words again and joins the commit.
void NvTegraDc::program_legacy_blending(uint32_t* planes) {
  uint32_t requested[3];
  for (uint32_t w = 0; w < kLegacyWindows; ++w) requested[w] = windows_[w].enabled ? windows_[w].plane.zpos : w;
  uint32_t ranks[3];
  normalize_legacy_zpos(requested, ranks);
  NvTegraLegacyBlendInput inputs[3];
  for (uint32_t w = 0; w < kLegacyWindows; ++w) {
    inputs[w].zpos = ranks[w];
    inputs[w].alpha = windows_[w].enabled && windows_[w].format.alpha;
  }
  for (uint32_t w = 0; w < kLegacyWindows; ++w) {
    if (!windows_[w].enabled) continue;
    const NvTegraLegacyBlend blend = legacy_blend(w, inputs);
    window_write(w, DC_WIN_BLEND_NOKEY, blend.nokey);
    window_write(w, DC_WIN_BLEND_1WIN, blend.one_window);
    window_write(w, DC_WIN_BLEND_2WIN_X, blend.two_window_x);
    window_write(w, DC_WIN_BLEND_2WIN_Y, blend.two_window_y);
    window_write(w, DC_WIN_BLEND_3WIN_XY, blend.three_window);
    *planes |= sc::WIN_A_ACT_REQ << w;
  }
}

int NvTegraDc::program_window_nvdisplay(uint32_t w) {
  WindowState& ws = windows_[w];
  if (!ws.assigned) {
    const int error = config_.hub->assign(*this, w);
    if (error != 0) [[unlikely]] return error;
    ws.assigned = true;
  }
  const NvTegraPlane& p = ws.plane;
  const NvTegraWindowFormat& fm = ws.format;
  const NvTegraTiling tiling = tiling_of_modifier(p.modifier, *config_.soc).value_or(NvTegraTiling());
  // 1, 2
  window_write(w, DC_WIN_CORE_ACT_CONTROL, DC_WIN_CORE_ACT_CONTROL_::VCOUNTER);
  const NvTegraBlend blend = new_blend(p.zpos);
  window_write(w, DC_WIN_BLEND_MATCH_SELECT, blend.match_select);
  window_write(w, DC_WIN_BLEND_NOMATCH_SELECT, blend.nomatch_select);
  window_write(w, DC_WIN_BLEND_LAYER_CONTROL, blend.layer_control);
  // 3, 4: the input scaler
  const bool h_scale = p.src_w != p.dst_w, v_scale = p.src_h != p.dst_h;
  if (h_scale || v_scale) {
    const uint32_t min_width = p.src_w < p.dst_w ? p.src_w : p.dst_w;
    const Optional<NvTegraScalerTaps> taps =
        scaler_taps(min_width, window_read(w, DC_WINC_PRECOMP_WGRP_PIPE_CAPC), window_read(w, DC_WINC_PRECOMP_WGRP_PIPE_CAPE));
    if (!taps.has_value()) [[unlikely]] return E::kEinval;
    window_write(w, DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER, scaler_taps_value(taps.value()));
  }
  namespace su = DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_USAGE_;
  uint32_t usage = 0;
  if (h_scale) {
    const uint32_t increment = scaler_phase_increment(p.src_w, p.dst_w);
    window_write(w, DC_WIN_SET_INPUT_SCALER_HPHASE_INCR, increment);
    window_write(w, DC_WIN_SET_INPUT_SCALER_H_START_PHASE, scaler_start_phase(increment));
  } else {
    usage |= su::INPUT_SCALER_HBYPASS;
  }
  if (v_scale) {
    const uint32_t increment = scaler_phase_increment(p.src_h, p.dst_h);
    window_write(w, DC_WIN_SET_INPUT_SCALER_VPHASE_INCR, increment);
    window_write(w, DC_WIN_SET_INPUT_SCALER_V_START_PHASE, scaler_start_phase(increment));
  } else {
    usage |= su::INPUT_SCALER_VBYPASS;
  }
  window_write(w, DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_USAGE, usage);
  // 5, 6
  window_write(w, DC_WINBUF_CDE_CONTROL, 0);
  window_write(w, DC_WIN_COLOR_DEPTH, fm.color_depth);
  window_write(w, DC_WIN_PRECOMP_WGRP_PARAMS, 0);
  // 7
  window_write(w, DC_WIN_POSITION, DC_WIN_POSITION_::V_POSITION(p.dst_y) | DC_WIN_POSITION_::H_POSITION(p.dst_x));
  window_write(w, DC_WIN_SIZE, DC_WIN_SIZE_::V_SIZE(p.dst_h) | DC_WIN_SIZE_::H_SIZE(p.dst_w));
  window_write(w, DC_WIN_WIN_OPTIONS, wo::WIN_ENABLE | wo::COLOR_EXPAND);
  window_write(w, DC_WIN_CROPPED_SIZE, DC_WIN_SIZE_::V_SIZE(p.src_h) | DC_WIN_SIZE_::H_SIZE(p.src_w));
  // 8: 40-bit addresses, bit 39 for the GPU sector layout (Tegra194)
  const uint64_t sector = tiling.gpu_sector_layout ? 1ull << 39 : 0;
  window_write(w, DC_WINBUF_START_ADDR_HI, high32(p.address[0] | sector));
  window_write(w, DC_WINBUF_START_ADDR, low32(p.address[0]));
  window_write(w, DC_WIN_PLANAR_STORAGE, DC_WIN_PLANAR_STORAGE_::PITCH(p.pitch[0]));
  if (fm.planes == 3) {
    window_write(w, DC_WINBUF_START_ADDR_HI_U, high32(p.address[1] | sector));
    window_write(w, DC_WINBUF_START_ADDR_U, low32(p.address[1]));
    window_write(w, DC_WINBUF_START_ADDR_HI_V, high32(p.address[2] | sector));
    window_write(w, DC_WINBUF_START_ADDR_V, low32(p.address[2]));
    window_write(w, DC_WIN_PLANAR_STORAGE_UV, DC_WIN_PLANAR_STORAGE_UV_::PITCH_U(p.pitch[1]) | DC_WIN_PLANAR_STORAGE_UV_::PITCH_V(p.pitch[2]));
  } else {
    window_write(w, DC_WINBUF_START_ADDR_HI_U, 0);
    window_write(w, DC_WINBUF_START_ADDR_U, 0);
    window_write(w, DC_WINBUF_START_ADDR_HI_V, 0);
    window_write(w, DC_WINBUF_START_ADDR_V, 0);
    window_write(w, DC_WIN_PLANAR_STORAGE_UV, 0);
  }
  // 9: input parameters
  namespace sp = DC_WIN_SET_PARAMS_;
  uint32_t params = sp::CLAMP_BEFORE_BLEND | sp::INPUT_RANGE_FULL;
  params |= fm.yuv ? sp::DEGAMMA_YUV8_10 | sp::COLOR_SPACE_YUV_2020 : sp::DEGAMMA_SRGB;   // every YUV format of the list has 8 bits per component
  window_write(w, DC_WIN_SET_PARAMS, params);
  // 10: x in bits 15:0, y in 31:16 (the downstream order, section 16)
  window_write(w, DC_WINBUF_CROPPED_POINT,
               DC_WINBUF_CROPPED_POINT_::OFFSET_Y(p.src_y >> 16) | DC_WINBUF_CROPPED_POINT_::OFFSET_X(p.src_x >> 16));
  // 11
  namespace sk = DC_WINBUF_SURFACE_KIND_;
  const uint32_t kind = tiling.mode == NvTegraTilingMode::Block ? sk::DC_WINBUF_SURFACE_KIND_BLOCK | sk::DC_WINBUF_SURFACE_KIND_BLOCK_HEIGHT(tiling.value)
                                                                : sk::DC_WINBUF_SURFACE_KIND_BLOCK_HEIGHT(0) | sk::DC_WINBUF_SURFACE_KIND_PITCH;
  window_write(w, DC_WINBUF_SURFACE_KIND, kind);
  // 12
  window_write(w, DC_WIN_WINDOW_SET_CONTROL, window_read(w, DC_WIN_WINDOW_SET_CONTROL) & ~DC_WIN_WINDOW_SET_CONTROL_::CONTROL_CSC_ENABLE);
  if (!commit_window_nvdisplay(w)) [[unlikely]] {
    fail("window update not taken");
    return E::kEtimedout;
  }
  return 0;
}

int NvTegraDc::release_window(uint32_t w) {
  WindowState& ws = windows_[w];
  if (!ws.assigned) return 0;
  config_.hub->release(*this, w);
  ws.assigned = false;
  commit_hub();
  return 0;
}

int NvTegraDc::set_window(uint32_t window, const NvTegraPlane& plane) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return E::kEinval;
  NvTegraWindowFormat format;
  const int checked = check_plane(window, plane, &format);
  if (checked != 0) [[unlikely]] return checked;
  WindowState& ws = windows_[window];
  const WindowState previous = ws;
  ws.plane = plane;
  ws.format = format;
  ws.enabled = true;
  const int error = nvdisplay() ? program_window_nvdisplay(window) : program_window_legacy(window);
  if (error != 0) [[unlikely]] {
    const bool assigned = ws.assigned;
    ws = previous;
    ws.assigned = assigned;
    if (!previous.enabled && assigned) (void)release_window(window);
    return error;
  }
  return 0;
}

int NvTegraDc::disable_window(uint32_t window) {
  kernel::ScopedMutex guard(mutex_);
  if (window >= windows()) [[unlikely]] return E::kEinval;
  WindowState& ws = windows_[window];
  if (!ws.enabled) return 0;
  ws.enabled = false;
  if (!enabled_) return 0;
  window_write(window, DC_WIN_WIN_OPTIONS, window_read(window, DC_WIN_WIN_OPTIONS) & ~wo::WIN_ENABLE);
  if (nvdisplay()) {
    const bool taken = commit_window_nvdisplay(window);
    (void)release_window(window);
    return taken ? 0 : E::kEtimedout;
  }
  uint32_t planes = sc::WIN_A_ACT_REQ << window;
  if (features_->has_legacy_blending) program_legacy_blending(&planes);
  commit_legacy(planes);
  return 0;
}

// --- the cursor (12.5)

int NvTegraDc::program_cursor() {
  namespace ca = DC_DISP_CURSOR_START_ADDR_;
  namespace cb = DC_DISP_BLEND_CURSOR_CONTROL_;
  const NvTegraCursor& c = cursor_;
  const uint32_t size = cursor_size_code(c.size, c.size).value_or(0);
  write(DC_DISP_CURSOR_START_ADDR, (nvdisplay() ? 0 : ca::CURSOR_CLIP_DISPLAY) | size | (static_cast<uint32_t>(c.address >> 10) & 0x3FFFFF));
  write(DC_DISP_CURSOR_START_ADDR_HI, high32(c.address));
  write(DC_DISP_DISP_WIN_OPTIONS, read(DC_DISP_DISP_WIN_OPTIONS) | DC_DISP_DISP_WIN_OPTIONS_::CURSOR_ENABLE);
  uint32_t blend = read(DC_DISP_BLEND_CURSOR_CONTROL) & ~(cb::CURSOR_DST_BLEND_MASK | cb::CURSOR_SRC_BLEND_MASK);
  if (nvdisplay()) blend &= ~cb::CURSOR_COMPOSITION_MODE_XOR;
  else blend |= cb::CURSOR_MODE_NORMAL;
  blend |= cb::CURSOR_DST_BLEND_NEG_K1_TIMES_SRC | cb::CURSOR_SRC_BLEND_K1_TIMES_SRC | cb::CURSOR_ALPHA;
  write(DC_DISP_BLEND_CURSOR_CONTROL, blend);
  if (nvdisplay()) {
    write(DC_DISP_PCALC_HEAD_SET_CROPPED_POINT_IN_CURSOR, 0);
    write(DC_DISP_PCALC_HEAD_SET_CROPPED_SIZE_IN_CURSOR, c.size << 16 | c.size);
  }
  write(DC_DISP_CURSOR_POSITION, cursor_position(c.x, c.y, nvdisplay()));
  commit_legacy(sc::CURSOR_ACT_REQ);
  return 0;
}

int NvTegraDc::set_cursor(const NvTegraCursor& cursor) {
  kernel::ScopedMutex guard(mutex_);
  if (!features_ || !features_->supports_cursor) [[unlikely]] return E::kEopnotsupp;
  if (!enabled_) [[unlikely]] return E::kEinval;
  if (!cursor_size_code(cursor.size, cursor.size).has_value() || cursor.fourcc != tables::fourcc::kArgb8888) [[unlikely]] return E::kEinval;
  if ((cursor.address & 0x3FF) != 0 || !fits(cursor.address, address_bits(*features_))) [[unlikely]] return E::kEinval;
  cursor_ = cursor;
  cursor_enabled_ = true;
  return program_cursor();
}

int NvTegraDc::move_cursor(int32_t x, int32_t y) {
  kernel::ScopedMutex guard(mutex_);
  if (!cursor_enabled_ || !enabled_) [[unlikely]] return E::kEinval;
  cursor_.x = x;
  cursor_.y = y;
  write(DC_DISP_CURSOR_POSITION, cursor_position(x, y, nvdisplay()));
  commit_legacy(sc::CURSOR_ACT_REQ);
  return 0;
}

int NvTegraDc::disable_cursor() {
  kernel::ScopedMutex guard(mutex_);
  if (!cursor_enabled_) return 0;
  cursor_enabled_ = false;
  if (!enabled_) return 0;
  write(DC_DISP_DISP_WIN_OPTIONS, read(DC_DISP_DISP_WIN_OPTIONS) & ~DC_DISP_DISP_WIN_OPTIONS_::CURSOR_ENABLE);
  commit_legacy(sc::CURSOR_ACT_REQ);
  return 0;
}

// --- outputs (12.6) and the colour pipeline (12.4)

int NvTegraDc::set_output_bits(uint32_t mask, uint32_t bits) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_) [[unlikely]] return E::kEinval;
  constexpr uint32_t kOutputBits = DC_DISP_DISP_WIN_OPTIONS_::HDMI_ENABLE | DC_DISP_DISP_WIN_OPTIONS_::DSI_ENABLE | DC_DISP_DISP_WIN_OPTIONS_::SOR1_TIMING_CYA |
                                   DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(0) | DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(1) | DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(2) |
                                   DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(3);
  if ((mask & ~kOutputBits) != 0) [[unlikely]] return E::kEinval;
  (void)config_.registers->update32(uint64_t{DC_DISP_DISP_WIN_OPTIONS} * 4, mask, bits);
  return 0;
}

int NvTegraDc::set_sor_protocol(uint32_t sor, uint32_t protocol) {
  kernel::ScopedMutex guard(mutex_);
  if (!nvdisplay() || !enabled_ || sor > 3 || protocol > 0xF) [[unlikely]] return E::kEinval;
  namespace sk = DC_DISP_CORE_SOR_SET_CONTROL_;
  (void)config_.registers->update32(uint64_t{DC_DISP_CORE_SOR_SET_CONTROL(sor)} * 4, sk::PROTOCOL_MASK, protocol << 8);
  return 0;
}

int NvTegraDc::set_output_lut(uint64_t lut) {
  kernel::ScopedMutex guard(mutex_);
  if (!nvdisplay() || !enabled_ || lut == 0 || !fits(lut, 40)) [[unlikely]] return E::kEinval;
  namespace lc = DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT_;
  lut_ = lut;
  write(DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE, low32(lut));
  write(DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE_HI, high32(lut));
  write(DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT, lc::OUTPUT_LUT_MODE_INTERPOLATE | lc::OUTPUT_LUT_SIZE_SIZE_1025);
  write(DC_DISP_DISP_COLOR_CONTROL, read(DC_DISP_DISP_COLOR_CONTROL) | DC_DISP_DISP_COLOR_CONTROL_::CMU_ENABLE_ENABLE);
  commit_general();
  return 0;
}

}  // namespace hardware::nv_tegra
