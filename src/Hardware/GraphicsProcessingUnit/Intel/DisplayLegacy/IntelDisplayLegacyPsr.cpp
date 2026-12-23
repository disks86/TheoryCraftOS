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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPsr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

// The SRD register block: fixed on Haswell, in the eDP transcoder's block on Broadwell (12.23 table).
constexpr uint32_t kHswSrdBase = 0x64800;
constexpr uint32_t kSrdCtl = 0x00;
constexpr uint32_t kSrdAuxCtl = 0x10;
constexpr uint32_t kSrdAuxData = 0x14;
constexpr uint32_t kSrdStatus = 0x40;
constexpr uint32_t kSrdPerfCnt = 0x44;
constexpr uint32_t kSrdDebug = 0x60;

// The exit message (enable step 2): a native AUX write (request 8) of one byte, DP_SET_POWER (0x600) = 1 (D0).
constexpr uint8_t kExitMessage[5] = {0x80, 0x06, 0x00, 0x00, 0x01};

// The VSC SDP the eDP transcoder sends for PSR: header HB0 0, HB1 7 (VSC), HB2 2 (revision 2: PSR), HB3 8 (valid data bytes), from
// the DisplayPort standard; 36 bytes (VIDEO_DIP_VSC_DATA_SIZE), the data bytes zero.
constexpr uint8_t kVscHeader[4] = {0x00, 0x07, 0x02, 0x08};
constexpr uint32_t kVscDwords = 9;

bool psr_platform(Platform p) {
  return p == Platform::Haswell || p == Platform::Broadwell;
}

}  // namespace

const char* psr_check_name(PsrCheck check) {
  switch (check) {
    case PsrCheck::Ok: return "ok";
    case PsrCheck::WrongPlatform: return "wrong platform";
    case PsrCheck::NotPortA: return "not port A";
    case PsrCheck::NoSinkSupport: return "no sink support";
    case PsrCheck::BadSetupTime: return "bad setup time";
    case PsrCheck::SetupTooLong: return "setup too long";
    case PsrCheck::Interlaced: return "interlaced";
    case PsrCheck::Audio: return "audio";
  }
  return "unknown";
}

bool read_psr_sink(IDpcdAux& aux, const Dpcd::Capabilities& caps, PsrSink* out) {
  if (out == nullptr) [[unlikely]] return false;
  *out = PsrSink{};
  uint8_t block[2] = {};
  if (!aux.dpcd_read(psr::kDpcdPsrSupport, ByteView(block, 2))) [[unlikely]] return false;
  out->version = block[0];
  out->caps = block[1];
  uint8_t latency = 0;
  out->sync_latency = aux.dpcd_read(psr::kDpcdSyncLatency, ByteView(&latency, 1)) ? static_cast<uint8_t>(latency & 0xF) : psr::kDefaultSyncLatency;
  out->tps3 = caps.tps3;
  return true;
}

Optional<uint32_t> psr_setup_time_us(uint8_t caps) {
  const uint32_t code = (caps >> 1) & 7u;
  if (code == 7) [[unlikely]] return {};
  return 330 - 55 * code;
}

uint32_t psr_tp_code(uint32_t us) {
  if (us == 0) return 3;
  if (us <= 100) return 1;
  if (us <= 500) return 0;
  return 2;
}

PsrSettings psr_settings_from_vbt(const VbtPsr& vbt) {
  PsrSettings s;
  s.link_standby = vbt.full_link;
  s.idle_frames = vbt.idle_frames;
  s.tp1_us = vbt.tp1_wakeup_us;
  s.tp2_tp3_us = vbt.tp2_tp3_wakeup_us;
  return s;
}

Optional<PsrPlan> plan_psr(const Chip& chip, const PsrRequest& request, PsrCheck* why) {
  const auto fail = [why](PsrCheck check) -> Optional<PsrPlan> {
    if (why) *why = check;
    return {};
  };
  const Platform p = chip.platform;
  if (!psr_platform(p)) [[unlikely]] return fail(PsrCheck::WrongPlatform);
  if (request.ddi_port != 0) [[unlikely]] return fail(PsrCheck::NotPortA);
  if (request.sink.version == 0) [[unlikely]] return fail(PsrCheck::NoSinkSupport);
  if (request.mode.interlace) [[unlikely]] return fail(PsrCheck::Interlaced);
  if (request.audio) [[unlikely]] return fail(PsrCheck::Audio);
  const Optional<uint32_t> setup_us = psr_setup_time_us(request.sink.caps);
  if (!setup_us.has_value()) [[unlikely]] return fail(PsrCheck::BadSetupTime);
  const DisplayMode& m = request.mode;
  if (m.htotal == 0 || m.clock_khz == 0 || m.vtotal <= m.vdisplay) [[unlikely]] return fail(PsrCheck::SetupTooLong);
  PsrPlan plan;
  const uint64_t line_ns_scaled = uint64_t{1000} * m.htotal;   // lines = us * clock_khz / (1000 * htotal), rounded up
  plan.setup_lines = static_cast<uint32_t>((uint64_t{setup_us.value()} * m.clock_khz + line_ns_scaled - 1) / line_ns_scaled);
  if (plan.setup_lines > uint32_t{m.vtotal} - m.vdisplay - 1u) [[unlikely]] return fail(PsrCheck::SetupTooLong);

  // Idle frames: max(6, VBT, sync latency + 1), at most 15.
  uint32_t idle = 6;
  idle = request.settings.idle_frames > idle ? request.settings.idle_frames : idle;
  const uint32_t latency = uint32_t{request.sink.sync_latency} + 1;
  idle = latency > idle ? latency : idle;
  idle = idle > 15 ? 15 : idle;
  plan.idle_frames = idle;

  // TP times; workaround 0479: both zero is not allowed, TP2/TP3 then takes 100 us.
  const uint32_t tp1 = psr_tp_code(request.settings.tp1_us);
  const bool both_zero = request.settings.tp1_us == 0 && request.settings.tp2_tp3_us == 0;
  const uint32_t tp23 = both_zero ? psr_tp_code(100) : psr_tp_code(request.settings.tp2_tp3_us);

  uint32_t ctl = psr::kCtlEnable | idle | psr::kMaxSleepDefault << psr::kCtlMaxSleepShift | tp1 << psr::kCtlTp1TimeShift |
                 tp23 << psr::kCtlTp23TimeShift;
  // Haswell: the minimum link entry time stays at code 0 (8 lines); Broadwell marks the field reserved.
  if (request.settings.link_standby) ctl |= psr::kCtlLinkStandby;
  if (request.sink.tps3) ctl |= psr::kCtlTp1Tp3;   // the DDI source supports pattern 3 (12.7)
  if (p == Platform::Broadwell) ctl |= psr::kCtlCrcEnable;
  plan.srd_ctl = ctl;

  plan.debug = psr::kDebugMaskHpd | psr::kDebugMaskMemup | psr::kDebugMaskMaxSleep;
  if (p == Platform::Broadwell || request.haswell_ult) plan.debug |= psr::kDebugMaskLpsp;
  if (p == Platform::Haswell) plan.debug |= psr::kDebugMaskSpriteEnable;

  plan.sink_config = request.settings.link_standby ? psr::kEnCfgMainLinkActive : 0;
  if (p == Platform::Broadwell) plan.sink_config |= psr::kEnCfgCrcVerification;
  if (why) *why = PsrCheck::Ok;
  return plan;
}

bool IntelDisplayLegacyPsr::exists() const {
  return psr_platform(io_.platform()) && aux_.exists();
}

uint32_t IntelDisplayLegacyPsr::address(uint32_t offset_in_block, uint32_t element) const {
  const uint32_t base = io_.platform() == Platform::Haswell ? kHswSrdBase : io_.address(reg::kEdpPsrCtl, kTranscoderEdp);
  return base + offset_in_block + 4 * element;
}

bool IntelDisplayLegacyPsr::write_sink(uint8_t value) {
  return aux_.dpcd_write(psr::kDpcdPsrEnCfg, ConstByteView(&value, 1));
}

void IntelDisplayLegacyPsr::write_vsc() {
  const uint32_t ctl_address = io_.address(reg::kHswTvideoDipCtl, kTranscoderEdp);
  driver::IRegisterSpace& mmio = io_.mmio();
  uint32_t ctl = mmio.read32(ctl_address) & ~reg::kVideoDipEnableVscHsw;
  mmio.write32(ctl_address, ctl);
  const uint32_t header = uint32_t{kVscHeader[0]} | uint32_t{kVscHeader[1]} << 8 | uint32_t{kVscHeader[2]} << 16 | uint32_t{kVscHeader[3]} << 24;
  for (uint32_t i = 0; i < kVscDwords; ++i) io_.write(reg::kHswTvideoDipVscData, i == 0 ? header : 0, kTranscoderEdp, i);
  ctl |= reg::kVideoDipEnableVscHsw;
  mmio.write32(ctl_address, ctl);
  (void)mmio.read32(ctl_address);
}

DisplayStatus IntelDisplayLegacyPsr::enable(const PsrPlan& plan, bool unmask_error) {
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (enabled_) [[unlikely]] return DisplayStatus::WrongState;
  driver::IRegisterSpace& mmio = io_.mmio();
  // Step 1: the sink, without and then with the enable bit.
  if (!write_sink(plan.sink_config) || !write_sink(static_cast<uint8_t>(plan.sink_config | psr::kEnCfgEnable))) [[unlikely]] {
    (void)write_sink(0);
    return DisplayStatus::LinkFailed;
  }
  // Step 2: the exit message, big-endian into SRD_AUX_DATA, then the AUX control fields the hardware uses.
  for (uint32_t i = 0; i < sizeof(kExitMessage); i += 4) {
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      const uint32_t index = i + b;
      const uint32_t byte = index < sizeof(kExitMessage) ? kExitMessage[index] : 0;
      word |= byte << (24 - 8 * b);
    }
    mmio.write32(address(kSrdAuxData, i / 4), word);
  }
  const uint32_t fields = reg::kDpAuxChCtlTimeOutMask.mask() | reg::kDpAuxChCtlMessageSizeMask.mask() |
                          reg::kDpAuxChCtlPrecharge2USMask.mask() | reg::kDpAuxChCtlBitClock2XMask.mask();
  mmio.write32(address(kSrdAuxCtl), aux_.control_value(sizeof(kExitMessage), aux_.divider(0)) & fields);
  // Step 3: the exit events that are masked.
  mmio.write32(address(kSrdDebug), plan.debug);
  // Step 4: the error interrupt.
  if (unmask_error) (void)io_.modify(reg::kEdpPsrImr, psr::kIrqError, 0);
  // The enable order: the VSC DIP of the eDP transcoder, the chicken bits (section 7.2), then SRD_CTL.
  write_vsc();
  if ((io_.read(reg::kChickenPar11) & reg::kHswMaskVblToPipeInSrd) == 0) (void)io_.modify(reg::kChickenPar11, 0, reg::kHswMaskVblToPipeInSrd);
  const uint32_t unmask = io_.platform() == Platform::Haswell ? kHswUnmaskVblToRegsInSrd : kBdwUnmaskVblToRegsInSrd;
  for (uint32_t pipe = 0; pipe < io_.map().pipes(); ++pipe) {
    const uint32_t chicken = kChickenPipesl1 + pipe * kChickenPipesl1Stride;
    const uint32_t value = mmio.read32(chicken);
    if ((value & unmask) == 0) mmio.write32(chicken, value | unmask);
  }
  // Step 5.
  const uint32_t ctl_address = address(kSrdCtl);
  const uint32_t preserved = mmio.read32(ctl_address) & psr::kCtlRestoreActiveContext;
  mmio.write32(ctl_address, preserved | plan.srd_ctl);
  plan_ = plan;
  enabled_ = true;
  active_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyPsr::force_exit(uint8_t pipe) {
  if (!enabled_) [[unlikely]] return DisplayStatus::WrongState;
  if (pipe >= io_.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  io_.write(reg::kCursurflive, 0, pipe);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyPsr::deactivate() {
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!active_) return DisplayStatus::Ok;
  driver::IRegisterSpace& mmio = io_.mmio();
  const uint32_t ctl_address = address(kSrdCtl);
  mmio.write32(ctl_address, mmio.read32(ctl_address) & ~psr::kCtlEnable);
  active_ = false;
  const bool idle = mmio.poll32(address(kSrdStatus), 7u << psr::kStatusStateShift, 0, io_.time(), psr::kIdleTimeoutUs, psr::kIdlePollUs);
  return idle ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyPsr::activate() {
  if (!enabled_) [[unlikely]] return DisplayStatus::WrongState;
  if (active_) return DisplayStatus::Ok;
  driver::IRegisterSpace& mmio = io_.mmio();
  const uint32_t ctl_address = address(kSrdCtl);
  mmio.write32(ctl_address, mmio.read32(ctl_address) | psr::kCtlEnable);
  active_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyPsr::disable() {
  if (!exists()) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!enabled_) return DisplayStatus::Ok;
  DisplayStatus status = deactivate();
  if (!write_sink(0) && status == DisplayStatus::Ok) [[unlikely]] status = DisplayStatus::LinkFailed;
  (void)io_.modify(reg::kEdpPsrImr, 0, psr::kIrqError);
  enabled_ = false;
  return status;
}

void IntelDisplayLegacyPsr::before_link_training() {
  if (!exists() || training_) return;
  driver::IRegisterSpace& mmio = io_.mmio();
  const uint32_t ctl_address = address(kSrdCtl);
  const uint32_t ctl = mmio.read32(ctl_address);
  saved_sleep_ = ctl & psr::kCtlMaxSleepMask;
  mmio.write32(ctl_address, ctl & ~psr::kCtlMaxSleepMask);
  training_ = true;
}

void IntelDisplayLegacyPsr::after_transcoder_enable() {
  if (!exists() || !training_) return;
  driver::IRegisterSpace& mmio = io_.mmio();
  const uint32_t ctl_address = address(kSrdCtl);
  mmio.write32(ctl_address, (mmio.read32(ctl_address) & ~psr::kCtlMaxSleepMask) | saved_sleep_);
  training_ = false;
}

uint32_t IntelDisplayLegacyPsr::take_interrupts() {
  if (!exists()) [[unlikely]] return 0;
  const uint32_t bits = io_.read(reg::kEdpPsrIir) & psr::kIrqAll;
  if (bits == 0) return 0;
  io_.write(reg::kEdpPsrIir, bits);
  if ((bits & psr::kIrqError) != 0 && active_) {
    // An AUX or link error during exit: PSR stays off until activated again.
    const uint32_t ctl_address = address(kSrdCtl);
    io_.mmio().write32(ctl_address, io_.mmio().read32(ctl_address) & ~psr::kCtlEnable);
    active_ = false;
  }
  return bits;
}

PsrState IntelDisplayLegacyPsr::state() const {
  if (!exists()) [[unlikely]] return PsrState::Unknown;
  const uint32_t state = io_.mmio().read32(address(kSrdStatus)) >> psr::kStatusStateShift;
  return state <= 6 ? static_cast<PsrState>(state) : PsrState::Unknown;
}

uint32_t IntelDisplayLegacyPsr::residency() const {
  if (!exists()) [[unlikely]] return 0;
  return io_.mmio().read32(address(kSrdPerfCnt));
}

}  // namespace hardware::intel_display_legacy
