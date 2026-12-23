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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using driver::ResourceStatus;
using namespace dsi_reg;
namespace ctl = DSI_CONTROL_;
namespace hc = DSI_HOST_CONTROL_;
namespace st = DSI_STATUS_;

// The corrected format table of 12.9, indexed by NvTegraDsiFormat (Rgb888, Rgb666, Rgb666Packed, Rgb565).
constexpr NvTegraDsiFormatInfo kFormats[4] = {
    {3, 3, 1, 0x3E, 24},   // 24BIT_P
    {2, 3, 1, 0x2E, 18},   // 18BIT_NP: loosely packed, 24 bits per pixel on the wire
    {1, 9, 4, 0x1E, 18},   // 18BIT_P: packed
    {0, 2, 1, 0x0E, 16},   // 16BIT_P
};

constexpr NvTegraDsiChip kChips[] = {
    {NvTegraSoc::Tegra20, 1, true, false},
    {NvTegraSoc::Tegra30, 1, true, false},
    {NvTegraSoc::Tegra114, 2, false, true},
    {NvTegraSoc::Tegra124, 2, false, true},
    {NvTegraSoc::Tegra210, 4, false, true},
};

// Packet sequence words (12.9): three packet slots, each an ID (data type and enable bit) and an index into the DSI_PKT_LEN registers; bit 30 goes to low
// power after the word.
constexpr uint32_t kPktLp = 1u << 30;
constexpr uint32_t pkt0(uint32_t id, uint32_t len) { return (id & 0x3F) << 3 | 1u << 9 | (len & 7); }
constexpr uint32_t pkt1(uint32_t id, uint32_t len) { return (id & 0x3F) << 13 | 1u << 19 | (len & 7) << 10; }
constexpr uint32_t pkt2(uint32_t id, uint32_t len) { return (id & 0x3F) << 23 | 1u << 29 | (len & 7) << 20; }
constexpr uint8_t kVss = 0x01, kVse = 0x11, kHss = 0x21, kHse = 0x31, kEot = 0x08, kBlank = 0x19, kDcsLongWrite = 0x39;

constexpr uint32_t kTriggerAcknowledge = 0x84, kTriggerEscape = 0x87;

constexpr uint64_t kTransferTimeoutUs = 250'000;
constexpr uint64_t kIdleTimeoutUs = 100'000;
constexpr uint64_t kPollIntervalUs = 1000;
constexpr uint64_t kPowerSettleUs = 5000;      // 5-10 ms
constexpr uint64_t kSoftResetUs = 300;         // 300-1000 µs
constexpr uint64_t kFifoResetUs = 10;          // 10-20 µs
constexpr uint64_t kResetDelayUs = 1000;       // 1-2 ms

constexpr const char* kSupply = "avdd-dsi-csi";

uint32_t round_div(uint64_t value, uint64_t divisor) { return static_cast<uint32_t>((value + divisor / 2) / divisor); }

// field(v, hwinc) of 12.9: the rounded count of byte periods less the hardware's own increment, in 8 bits (it wraps as the reference's does).
uint32_t timing_field(uint32_t ns, uint32_t byte_period_ns, uint32_t hwinc) { return (round_div(ns, byte_period_ns) - hwinc) & 0xFF; }

uint32_t cap16(uint64_t value) { return value > 0xFFFF ? 0xFFFF : static_cast<uint32_t>(value); }

uint64_t ceil_div(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }

}  // namespace

const NvTegraDsiFormatInfo& dsi_format_info(NvTegraDsiFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < 4 ? index : 0];
}

Optional<NvTegraDsiClock> dsi_clock(uint64_t pixel_hz, NvTegraDsiFormat format, uint32_t lanes) {
  if (pixel_hz == 0 || lanes == 0 || lanes > 8 || pixel_hz > 0xFFFFFFFFull) [[unlikely]] return Optional<NvTegraDsiClock>();
  const NvTegraDsiFormatInfo& f = dsi_format_info(format);
  NvTegraDsiClock clock;
  clock.byte_hz = pixel_hz * f.mul / (uint64_t{f.div} * lanes);
  // PLL_D at the per-lane bit rate, rounded up to whole MHz.
  clock.plld_hz = ceil_div(clock.byte_hz * 8, 1'000'000) * 1'000'000;
  if (clock.plld_hz == 0) [[unlikely]] return Optional<NvTegraDsiClock>();
  clock.period_ns = round_div(1'000'000'000ull, clock.plld_hz);
  if (clock.period_ns == 0) [[unlikely]] return Optional<NvTegraDsiClock>();
  const uint32_t steps = 8u * f.mul / (uint32_t{f.div} * lanes);
  if (steps < 2 || steps - 2 > 0xFF) [[unlikely]] return Optional<NvTegraDsiClock>();
  // The DC is fed from pll_d_out0, the fixed divide-by-2 tap of PLL_D (12.6, 12.9, 16).
  clock.dc.parent_hz = clock.plld_hz / 2;
  clock.dc.dc_hz = clock.plld_hz / 2;
  clock.dc.shift_divider = steps - 2;
  return clock;
}

NvTegraDphyTiming dphy_timing(uint32_t p) {
  NvTegraDphyTiming t;
  t.clkpost = 70 + 52 * p;
  t.clkpre = 8;
  t.clkprepare = 65;
  t.clksettle = 95;
  t.clktrail = 80;
  t.clkzero = 260;
  t.hsexit = 120;
  t.hsprepare = 65 + 5 * p;
  t.hszero = 145 + 5 * p;
  t.hssettle = 85 + 6 * p;
  t.hsskip = 40;
  const uint32_t a = 32 * p, b = 60 + 16 * p;
  t.hstrail = a > b ? a : b;
  t.init = 100000;
  t.lpx = 60;
  t.taget = 5 * t.lpx;
  t.tago = 4 * t.lpx;
  t.tasure = 2 * t.lpx;
  t.wakeup = 1000000;
  return t;
}

bool dphy_timing_valid(const NvTegraDphyTiming& t, uint32_t p) {
  bool ok = t.clkpost >= 60 + 52 * p;
  ok &= t.hsprepare >= 40 + 4 * p;
  ok &= t.hsprepare <= 85 + 6 * p;
  ok &= t.hsprepare + t.hszero >= 145 + 10 * p;
  ok &= t.hssettle >= 85 + 6 * p;
  return ok;
}

NvTegraDsiPhyWords dsi_phy_words(const NvTegraDphyTiming& t, uint32_t period_ns) {
  const uint32_t byte = 8 * (period_ns == 0 ? 1 : period_ns);
  NvTegraDsiPhyWords w;
  w.timing0 = timing_field(t.hsexit, byte, 1) << 24 | timing_field(t.hstrail, byte, 0) << 16 | timing_field(t.hszero, byte, 3) << 8 |
              timing_field(t.hsprepare, byte, 1);
  w.timing1 = timing_field(t.clktrail, byte, 1) << 24 | timing_field(t.clkpost, byte, 1) << 16 | timing_field(t.clkzero, byte, 1) << 8 |
              timing_field(t.lpx, byte, 1);
  w.timing2 = timing_field(t.clkprepare, byte, 1) << 16 | timing_field(t.clkpre, byte, 1) << 8 | timing_field(0xFF * byte, byte, 0);
  w.bta = timing_field(t.taget, byte, 1) << 16 | timing_field(t.tasure, byte, 1) << 8 | timing_field(t.tago, byte, 1);
  return w;
}

NvTegraDsiPacketSequence dsi_packet_sequence(NvTegraDsiMode mode, NvTegraDsiFormat format) {
  const uint32_t pixel = dsi_format_info(format).data_type;
  NvTegraDsiPacketSequence s;
  uint32_t* w = s.words;
  switch (mode) {
    case NvTegraDsiMode::SyncPulse: {
      const uint32_t line = pkt0(kHss, 0) | pkt1(kBlank, 1) | pkt2(kHse, 0);
      const uint32_t active = pkt0(kBlank, 2) | pkt1(pixel, 3) | pkt2(kBlank, 4);
      w[0] = pkt0(kVss, 0) | pkt1(kBlank, 1) | pkt2(kHse, 0) | kPktLp;
      w[2] = pkt0(kVse, 0) | pkt1(kBlank, 1) | pkt2(kHse, 0) | kPktLp;
      w[4] = w[8] = line | kPktLp;
      w[6] = w[10] = line;
      w[7] = w[11] = active;
      break;
    }
    case NvTegraDsiMode::SyncEvent: {
      w[0] = pkt0(kVss, 0) | pkt1(kEot, 7) | kPktLp;
      w[2] = w[4] = w[8] = pkt0(kHss, 0) | pkt1(kEot, 7) | kPktLp;
      w[6] = w[10] = pkt0(kHss, 0) | pkt1(kBlank, 2) | pkt2(pixel, 3);
      w[7] = w[11] = pkt0(kBlank, 4);
      break;
    }
    case NvTegraDsiMode::Command:
      w[6] = pkt0(kDcsLongWrite, 3) | kPktLp;
      w[10] = pkt0(kDcsLongWrite, 5) | kPktLp;
      break;
  }
  return s;
}

Optional<NvTegraDsiLengths> dsi_lengths(const NvTegraMode& mode, NvTegraDsiFormat format, NvTegraDsiMode dsi_mode, bool ganged) {
  const Optional<NvTegraTimings> timings = mode_timings(mode);
  if (!timings.has_value()) [[unlikely]] return Optional<NvTegraDsiLengths>();
  const NvTegraDsiFormatInfo& f = dsi_format_info(format);
  const uint32_t halve = ganged ? 1 : 0;
  NvTegraDsiLengths l;
  if (dsi_mode == NvTegraDsiMode::Command) {
    const uint64_t bytes = 1 + uint64_t{mode.hdisplay >> halve} * f.mul / f.div;
    if (bytes > 0xFFFF) [[unlikely]] return Optional<NvTegraDsiLengths>();
    l.len23 = static_cast<uint32_t>(bytes) << 16;
    l.len45 = static_cast<uint32_t>(bytes) << 16;
    return l;
  }
  // (mode_timings ordered the mode: display <= sync start <= sync end <= total.)
  const uint64_t hact = (uint64_t{mode.hdisplay} * f.mul / f.div) >> halve;
  const uint64_t hsw = (uint64_t{mode.hsync_end - mode.hsync_start} * f.mul / f.div) >> halve;
  uint64_t hbp = (uint64_t{mode.htotal - mode.hsync_end} * f.mul / f.div) >> halve;
  const uint64_t hfp = (uint64_t{mode.hsync_start - mode.hdisplay} * f.mul / f.div) >> halve;
  const bool pulses = dsi_mode == NvTegraDsiMode::SyncPulse;
  if (!pulses) hbp += hsw;
  // The packet overhead: 10 bytes of the sync packets, 14 of the back porch's, 8 of the front porch's. Without sync pulses the sync length is not sent.
  if (hbp < 14 || hfp < 8 || (pulses && hsw < 10)) [[unlikely]] return Optional<NvTegraDsiLengths>();
  const uint64_t sync = hsw >= 10 ? hsw - 10 : 0;
  if (hact > 0xFFFF || sync > 0xFFFF || hbp - 14 > 0xFFFF || hfp - 8 > 0xFFFF) [[unlikely]] return Optional<NvTegraDsiLengths>();
  l.len01 = static_cast<uint32_t>(sync) << 16;
  l.len23 = static_cast<uint32_t>(hact) << 16 | static_cast<uint32_t>(hbp - 14);
  l.len45 = static_cast<uint32_t>(hfp - 8);
  l.len67 = 0x0F0Fu << 16;
  return l;
}

uint32_t dsi_sol_delay(const NvTegraMode& mode, NvTegraDsiFormat format, uint32_t lanes, bool ganged) {
  const NvTegraDsiFormatInfo& f = dsi_format_info(format);
  if (!ganged || lanes == 0) return 8u * f.mul / f.div;
  // Start of line to valid, valid to FIFO, FIFO write (4 + 4 + 2 pixels) in byte clocks, plus the FIFO read delay.
  const uint64_t divisor = uint64_t{f.div} * lanes;
  const uint64_t delay = ceil_div(uint64_t{4 + 4 + 2} * f.mul, divisor) + 6;
  const uint64_t bclk = ceil_div(uint64_t{mode.htotal} * f.mul, divisor);
  const uint64_t bclk_ganged = ceil_div(bclk * lanes / 2, lanes);
  return static_cast<uint32_t>(bclk - bclk_ganged + delay + 20);
}

uint32_t dsi_vrefresh(const NvTegraMode& mode) {
  const uint64_t frame = uint64_t{mode.htotal} * mode.vtotal;
  if (frame == 0) [[unlikely]] return 1;
  const uint32_t rate = round_div(uint64_t{mode.clock_khz} * 1000, frame);
  return rate == 0 ? 1 : rate;
}

NvTegraDsiTimeouts dsi_timeouts(uint64_t byte_hz, uint32_t vrefresh) {
  namespace t0 = DSI_TIMEOUT_0_;
  namespace t1 = DSI_TIMEOUT_1_;
  const uint32_t rate = vrefresh == 0 ? 1 : vrefresh;
  NvTegraDsiTimeouts t;
  t.timeout0 = t0::DSI_TIMEOUT_LRX(0x2000) | t0::DSI_TIMEOUT_HTX(cap16(byte_hz / rate / 512));
  // 2 ms of byte clocks in units of 512 (the reference multiplies by 1000 where it means to divide and overflows the field; status file).
  t.timeout1 = t1::DSI_TIMEOUT_PR(cap16(2 * byte_hz / 512 / 1000)) | t1::DSI_TIMEOUT_TA(0x2000);
  return t;
}

bool dsi_is_long_packet(uint8_t type) {
  switch (type & 0x3F) {
    case 0x09: case 0x19: case 0x29: case 0x39:                       // null, blanking, generic long write, DCS long write
    case 0x0A: case 0x0B:                                             // picture parameter set, compressed pixel stream
    case 0x0C: case 0x1C: case 0x2C: case 0x0D: case 0x1D: case 0x3D: // YCbCr and 30/36-bit pixel streams
    case 0x0E: case 0x1E: case 0x2E: case 0x3E:                       // RGB pixel streams
      return true;
    default:
      return false;
  }
}

const NvTegraDsiChip* dsi_chip(NvTegraSoc soc) {
  if (soc == NvTegraSoc::Tegra132) soc = NvTegraSoc::Tegra124;
  for (const NvTegraDsiChip& chip : kChips) {
    if (chip.soc == soc) return &chip;
  }
  return nullptr;
}

// --- the link

int NvTegraDsiLink::transfer(const NvTegraDsiMessage& m, NvTegraDsiReply* reply) {
  return dsi_.transfer_locked(m.channel, m.type, m.tx, ConstByteView(), m.rx, m.low_power, m.request_ack, reply);
}

int NvTegraDsiLink::dcs_write(uint8_t command, ConstByteView parameters) {
  const uint8_t type = parameters.size() == 0 ? dsi_type::kDcsShortWrite0 : parameters.size() == 1 ? dsi_type::kDcsShortWrite1 : dsi_type::kDcsLongWrite;
  const uint8_t head[1] = {command};
  return dsi_.transfer_locked(channel_, type, ConstByteView(head, 1), parameters, ByteView(), dsi_.device_.low_power_commands, false, nullptr);
}

int NvTegraDsiLink::dcs_read(uint8_t command, ByteView data) {
  if (data.size() == 0) [[unlikely]] return E::kEinval;
  const uint8_t head[1] = {command};
  return dsi_.transfer_locked(channel_, dsi_type::kDcsRead, ConstByteView(head, 1), ConstByteView(), data, dsi_.device_.low_power_commands, false, nullptr);
}

int NvTegraDsiLink::generic_write(ConstByteView data) {
  const uint8_t type = data.size() == 0   ? dsi_type::kGenericShortWrite0
                       : data.size() == 1 ? dsi_type::kGenericShortWrite1
                       : data.size() == 2 ? dsi_type::kGenericShortWrite2
                                          : dsi_type::kGenericLongWrite;
  return dsi_.transfer_locked(channel_, type, data, ConstByteView(), ByteView(), dsi_.device_.low_power_commands, false, nullptr);
}

int NvTegraDsiLink::generic_read(ConstByteView parameters, ByteView data) {
  if (parameters.size() > 2 || data.size() == 0) [[unlikely]] return E::kEinval;
  const uint8_t type = parameters.size() == 0 ? dsi_type::kGenericRead0 : parameters.size() == 1 ? dsi_type::kGenericRead1 : dsi_type::kGenericRead2;
  return dsi_.transfer_locked(channel_, type, parameters, ConstByteView(), data, dsi_.device_.low_power_commands, false, nullptr);
}

// --- the controller

bool NvTegraDsi::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.soc || !config.registers || !config.time) [[unlikely]] return false;
  const NvTegraDsiChip* chip = dsi_chip(config.soc->soc);
  if (!chip) [[unlikely]] return false;
  if (config.registers->length() < uint64_t{DSI_INIT_SEQ_DATA_15 + 1} * 4) [[unlikely]] return false;
  if (chip->mipi_calibration && (!config.mipi || config.mipi_pads == 0)) [[unlikely]] return false;
  if (config.slave) {
    NvTegraDsi& s = *config.slave;
    // Ganged mode needs two controllers of the same SoC; the slave is free (not enabled, not another's slave, not a master itself).
    if (s.config_.slave || chip->controllers < 2 || s.config_.soc != config.soc || config.slave == this) [[unlikely]] return false;
    kernel::ScopedMutex guard(s.mutex_);
    if (!s.initialized_ || s.master_ || s.enabled_) [[unlikely]] return false;
    s.master_ = this;
  }
  config_ = config;
  chip_ = chip;
  initialized_ = true;
  (void)status_.assign("off");
  return true;
}

uint32_t NvTegraDsi::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraDsi::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

void NvTegraDsi::fail(const char* step) {
  status_.clear();
  (void)status_.append("dsi: ");
  (void)status_.append(step);
}

int NvTegraDsi::resource_error(const char* what, StringView name, ResourceStatus status) {
  status_.clear();
  (void)status_.append("dsi: ");
  (void)status_.append(what);
  (void)status_.append(" ");
  (void)status_.append(name);
  (void)status_.append(": ");
  (void)status_.append(driver::resource_status_name(status));
  return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

// 15.1 resume: the supply, the module and "lp" clocks, 1-2 ms, the reset released. Every failure undoes what was done; Unsupported (firmware-owned) and a
// missing optional resource count as done.
int NvTegraDsi::power_up() {
  if (powered_) return 0;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    const driver::PlatformDevice& d = *config_.device;
    const ResourceStatus supply = r->supply_enable(d, kSupply);
    if (supply != ResourceStatus::Ok && supply != ResourceStatus::NotFound && supply != ResourceStatus::Unsupported) [[unlikely]] {
      return resource_error("supply", kSupply, supply);
    }
    supply_on_ = supply == ResourceStatus::Ok;
    const auto undo_supply = [&] {
      if (supply_on_) (void)r->supply_disable(d, kSupply);
      supply_on_ = false;
    };
    ResourceStatus s = r->clock_enable(d, "dsi");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      undo_supply();
      return resource_error("clock", "dsi", s);
    }
    s = r->clock_enable(d, "lp");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported && s != ResourceStatus::NotFound) [[unlikely]] {
      (void)r->clock_disable(d, "dsi");
      undo_supply();
      return resource_error("clock", "lp", s);
    }
    config_.time->delay_us(kResetDelayUs);
    s = r->reset_release(d, "dsi");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      (void)r->clock_disable(d, "lp");
      (void)r->clock_disable(d, "dsi");
      undo_supply();
      return resource_error("reset", "dsi", s);
    }
  }
  powered_ = true;
  return 0;
}

// 15.1 suspend: reset asserted, 1-2 ms, the "lp" and module clocks off, the supply off.
void NvTegraDsi::power_down() {
  if (!powered_) return;
  powered_ = false;
  driver::IResourceControl* r = config_.resources;
  if (!r) return;
  const driver::PlatformDevice& d = *config_.device;
  (void)r->reset_assert(d, "dsi");
  config_.time->delay_us(kResetDelayUs);
  (void)r->clock_disable(d, "lp");
  (void)r->clock_disable(d, "dsi");
  if (supply_on_) (void)r->supply_disable(d, kSupply);
  supply_on_ = false;
}

// 12.9 pads (the MIPI calibration of the pads follows in enable()).
void NvTegraDsi::program_pads() {
  if (chip_->legacy_pads) {
    namespace p0 = DSI_PAD_CONTROL_0_;
    write(DSI_PAD_CONTROL_0, p0::DSI_PAD_CONTROL_LPUPADJ(1) | p0::DSI_PAD_CONTROL_LPDNADJ(1) | p0::DSI_PAD_CONTROL_PREEMP_EN(1) |
                                 p0::DSI_PAD_CONTROL_SLEWDNADJ(6) | p0::DSI_PAD_CONTROL_SLEWUPADJ(6) | p0::DSI_PAD_CONTROL_PDIO(0) |
                                 p0::DSI_PAD_CONTROL_PULLDN_ENAB(0));
    return;
  }
  constexpr uint32_t kPads[5] = {DSI_PAD_CONTROL_0, DSI_PAD_CONTROL_1, DSI_PAD_CONTROL_2, DSI_PAD_CONTROL_3, DSI_PAD_CONTROL_4};
  for (const uint32_t word : kPads) write(word, 0);
  namespace p0 = DSI_PAD_CONTROL_0_;
  namespace p2 = DSI_PAD_CONTROL_2_;
  namespace p3 = DSI_PAD_CONTROL_3_;
  write(DSI_PAD_CONTROL_0, p0::DSI_PAD_CONTROL_VS1_PULLDN(0) | p0::DSI_PAD_CONTROL_VS1_PDIO(0));
  write(DSI_PAD_CONTROL_2, p2::DSI_PAD_SLEW_UP(7) | p2::DSI_PAD_SLEW_DN(7) | p2::DSI_PAD_LP_UP(1) | p2::DSI_PAD_LP_DN(1) | p2::DSI_PAD_OUT_CLK(0));
  write(DSI_PAD_CONTROL_3, p3::DSI_PAD_PREEMP_PD_CLK(3) | p3::DSI_PAD_PREEMP_PU_CLK(3) | p3::DSI_PAD_PREEMP_PD(3) | p3::DSI_PAD_PREEMP_PU(3));
}

// The controller off (12.9 enable step 2 and the end of disable): no video, ganged mode off, POWER_CONTROL 0, then 5-10 ms.
void NvTegraDsi::disable_controller() {
  write(DSI_CONTROL, read(DSI_CONTROL) & ~ctl::DSI_CONTROL_VIDEO_ENABLE);
  if (chip_->controllers > 1) write(DSI_GANGED_MODE_CONTROL, 0);
  write(DSI_POWER_CONTROL, 0);
  config_.time->delay_us(kPowerSettleUs);
}

// 12.9 soft reset.
void NvTegraDsi::soft_reset() {
  write(DSI_POWER_CONTROL, 0);
  config_.time->delay_us(kSoftResetUs);
  write(DSI_POWER_CONTROL, DSI_POWER_CONTROL_::DSI_POWER_CONTROL_ENABLE);
  config_.time->delay_us(kSoftResetUs);
  if (read(DSI_TRIGGER) != 0) write(DSI_TRIGGER, 0);
}

// 12.9 enable step 3: the timeouts and the PHY timing, from clock_ (the master's clocks, copied to a slave).
void NvTegraDsi::program_timing() {
  const NvTegraDsiTimeouts t = dsi_timeouts(clock_.byte_hz, dsi_vrefresh(mode_));
  write(DSI_TIMEOUT_0, t.timeout0);
  write(DSI_TIMEOUT_1, t.timeout1);
  write(DSI_TO_TALLY, 0);
  const NvTegraDsiPhyWords w = dsi_phy_words(dphy_timing(clock_.period_ns), clock_.period_ns);
  write(DSI_PHY_TIMING_0, w.timing0);
  write(DSI_PHY_TIMING_1, w.timing1);
  write(DSI_PHY_TIMING_2, w.timing2);
  write(DSI_BTA_TIMING, w.bta);
}

// 12.9 configuration steps 1-7 for this controller: `start` and `size` are its half of the line when ganged.
void NvTegraDsi::configure(uint32_t pipe, uint32_t start, uint32_t size) {
  const NvTegraDsiFormatInfo& f = dsi_format_info(device_.format);
  const bool command = device_.mode == NvTegraDsiMode::Command;
  const bool ganged_link = config_.slave != nullptr || master_ != nullptr;
  // 1.
  write(DSI_CONTROL, ctl::DSI_CONTROL_CHANNEL(0) | ctl::DSI_CONTROL_FORMAT(f.code) | ctl::DSI_CONTROL_LANES(device_.lanes - 1) | ctl::DSI_CONTROL_SOURCE(pipe));
  write(DSI_MAX_THRESHOLD, kDsiVideoFifoWords);
  write(DSI_HOST_CONTROL, hc::DSI_HOST_CONTROL_HS);
  // 2.
  uint32_t value = read(DSI_CONTROL);
  value = device_.clock_non_continuous ? value | ctl::DSI_CONTROL_HS_CLK_CTRL : value & ~ctl::DSI_CONTROL_HS_CLK_CTRL;
  value &= ~ctl::DSI_CONTROL_TX_TRIG_FIELD;
  value = command ? value | ctl::DSI_CONTROL_DCS_ENABLE : value & ~ctl::DSI_CONTROL_DCS_ENABLE;
  value |= ctl::DSI_CONTROL_VIDEO_ENABLE;
  value &= ~ctl::DSI_CONTROL_HOST_ENABLE;
  write(DSI_CONTROL, value);
  // 3.
  const NvTegraDsiPacketSequence sequence = dsi_packet_sequence(device_.mode, device_.format);
  for (uint32_t i = 0; i < kDsiPacketSequenceWords; ++i) write(DSI_PKT_SEQ_0_LO + i, sequence.words[i]);
  // 4, 5. (Checked by enable().)
  const NvTegraDsiLengths lengths = dsi_lengths(mode_, device_.format, device_.mode, ganged_link).value();
  write(DSI_PKT_LEN_0_1, lengths.len01);
  write(DSI_PKT_LEN_2_3, lengths.len23);
  write(DSI_PKT_LEN_4_5, lengths.len45);
  write(DSI_PKT_LEN_6_7, lengths.len67);
  if (command) write(DSI_DCS_CMDS, 0x2Cu << 8 | 0x3Cu);   // write_memory_start, write_memory_continue
  // 6.
  write(DSI_SOL_DELAY, dsi_sol_delay(mode_, device_.format, device_.lanes * (ganged_link ? 2 : 1), ganged_link));
  // 7.
  if (ganged_link) {
    write(DSI_GANGED_MODE_START, start);
    write(DSI_GANGED_MODE_SIZE, size << 16 | size);
    write(DSI_GANGED_MODE_CONTROL, DSI_GANGED_MODE_CONTROL_::DSI_GANGED_MODE_CONTROL_ENABLE);
  }
}

// 12.9 host transfers. The payload is `first` then `rest` (a DCS command byte and its parameters need no copy). A transfer while the video stream runs puts
// DSI_CONTROL and DSI_HOST_CONTROL back as they were afterwards (step 5 overwrites them; status file).
int NvTegraDsi::transfer_locked(uint8_t channel, uint8_t type, ConstByteView first, ConstByteView rest, ByteView rx, bool low_power, bool request_ack,
                                NvTegraDsiReply* reply) {
  if (!powered_) [[unlikely]] return E::kEnodev;
  if (channel > 3 || (type & 0xC0) != 0) [[unlikely]] return E::kEinval;
  const uint64_t payload = first.size() + rest.size();
  const bool long_packet = dsi_is_long_packet(type);
  if ((!long_packet && payload > 2) || (long_packet && payload > 0xFFFF)) [[unlikely]] return E::kEinval;
  const auto byte_at = [&](uint64_t i) -> uint32_t { return i < first.size() ? first[i] : rest[i - first.size()]; };
  // The header: data identifier, then the length (long) or the two data bytes (short); the controller adds the ECC (and the payload's checksum).
  uint32_t header = uint32_t{channel} << 6 | type;
  if (long_packet) header |= static_cast<uint32_t>(payload) << 8;
  else {
    if (payload > 0) header |= byte_at(0) << 8;
    if (payload > 1) header |= byte_at(1) << 16;
  }
  const uint64_t bytes = 4 + (long_packet ? payload : 0);
  if (bytes > uint64_t{kDsiVideoFifoWords} * 4) [[unlikely]] return E::kEnospc;
  const bool response = rx.size() > 0 || request_ack;
  if (reply) *reply = NvTegraDsiReply();

  const bool restore = video_running_;
  const uint32_t saved_control = restore ? read(DSI_CONTROL) : 0;
  const uint32_t saved_host = restore ? read(DSI_HOST_CONTROL) : 0;
  const auto finish = [&](int result) {
    if (restore) {
      write(DSI_HOST_CONTROL, saved_host);
      write(DSI_CONTROL, saved_control);
    }
    return result;
  };
  // 2.
  if (read(DSI_STATUS) & (st::DSI_STATUS_UNDERFLOW | st::DSI_STATUS_OVERFLOW)) [[unlikely]] {
    write(DSI_HOST_CONTROL, hc::DSI_HOST_CONTROL_FIFO_RESET);
    config_.time->delay_us(kFifoResetUs);
  }
  // 3.
  write(DSI_POWER_CONTROL, DSI_POWER_CONTROL_::DSI_POWER_CONTROL_ENABLE);
  config_.time->delay_us(kPowerSettleUs);
  // 4, 5.
  uint32_t host = hc::DSI_HOST_CONTROL_CRC_RESET | hc::DSI_HOST_CONTROL_TX_TRIG_HOST | hc::DSI_HOST_CONTROL_CS | hc::DSI_HOST_CONTROL_ECC;
  if (!low_power) host |= hc::DSI_HOST_CONTROL_HS;
  if (bytes > uint64_t{kDsiHostFifoWords} * 4) host |= hc::DSI_HOST_CONTROL_FIFO_SEL;
  if (response) host |= hc::DSI_HOST_CONTROL_PKT_BTA;
  write(DSI_HOST_CONTROL, host);
  write(DSI_CONTROL, ctl::DSI_CONTROL_LANES(0) | ctl::DSI_CONTROL_HOST_ENABLE);
  // 6. The header, then the payload as little-endian words.
  write(DSI_WR_DATA, header);
  if (long_packet) {
    for (uint64_t i = 0; i < payload; i += 4) {
      uint32_t word = 0;
      for (uint64_t k = 0; k < 4 && i + k < payload; ++k) word |= byte_at(i + k) << (8 * k);
      write(DSI_WR_DATA, word);
    }
  }
  // 7.
  write(DSI_TRIGGER, DSI_TRIGGER_::DSI_TRIGGER_HOST);
  if (!config_.registers->poll32(uint64_t{DSI_TRIGGER} * 4, 0xFFFFFFFFu, 0, *config_.time, kTransferTimeoutUs, kPollIntervalUs)) [[unlikely]] {
    fail("host trigger timed out");
    return finish(E::kEtimedout);
  }
  if (!response) return finish(static_cast<int>(payload));
  // 8.
  const bool ready = driver::IRegisterSpace::poll(*config_.time, kTransferTimeoutUs, kPollIntervalUs, [&] { return (read(DSI_STATUS) & 0x1F) != 0; });
  if (!ready) [[unlikely]] {
    fail("no response");
    return finish(E::kEtimedout);
  }
  const int received = read_response(rx, reply);
  // A write that asked for an acknowledgement answers like any write: the payload bytes sent.
  return finish(received >= 0 && rx.size() == 0 ? static_cast<int>(payload) : received);
}

// 12.9 step 8: the trigger word, then the response's header and data. Every word the status counts is read, so the FIFO is empty afterwards. The generic
// short read responses (0x11, 0x12) are decoded like the DCS ones (16).
int NvTegraDsi::read_response(ByteView rx, NvTegraDsiReply* reply) {
  const uint32_t count = read(DSI_STATUS) & 0x1F;
  NvTegraDsiReply r;
  r.trigger = read(DSI_RD_DATA);
  if (r.trigger != kTriggerAcknowledge && r.trigger != kTriggerEscape) ++unknown_triggers_;
  int result = 0;
  if (count > 1) {
    const uint32_t value = read(DSI_RD_DATA);
    uint32_t left = count - 2;   // data words after the header
    const uint32_t type = value & 0x3F;
    switch (type) {
      case dsi_type::kRxAcknowledgeAndErrorReport:
        r.error_reported = true;
        r.error_report = static_cast<uint16_t>(value >> 8);
        break;
      case dsi_type::kRxDcsShort1:
      case dsi_type::kRxGenericShort1:
      case dsi_type::kRxDcsShort2:
      case dsi_type::kRxGenericShort2: {
        const uint32_t size = (type == dsi_type::kRxDcsShort1 || type == dsi_type::kRxGenericShort1) ? 1 : 2;
        for (uint32_t i = 0; i < size && i < rx.size(); ++i) rx[i] = static_cast<uint8_t>(value >> (8 + 8 * i));
        r.received = size < rx.size() ? size : static_cast<uint32_t>(rx.size());
        break;
      }
      case dsi_type::kRxDcsLong:
      case dsi_type::kRxGenericLong: {
        const uint64_t length = (value >> 8) & 0xFFFF;
        const uint64_t wanted = length < rx.size() ? length : rx.size();
        uint64_t copied = 0;
        for (; left > 0; --left) {
          const uint32_t word = read(DSI_RD_DATA);
          for (uint32_t k = 0; k < 4 && copied < wanted; ++k, ++copied) rx[copied] = static_cast<uint8_t>(word >> (8 * k));
        }
        r.received = static_cast<uint32_t>(copied);
        break;
      }
      default:
        fail("unexpected response type");
        result = E::kEproto;
        break;
    }
    for (; left > 0; --left) (void)read(DSI_RD_DATA);
  }
  if (result == 0) result = static_cast<int>(r.received);
  if (reply) *reply = r;
  return result;
}

int NvTegraDsi::transfer(const NvTegraDsiMessage& message, NvTegraDsiReply* reply) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (master_) [[unlikely]] return E::kEbusy;
  return transfer_locked(message.channel, message.type, message.tx, ConstByteView(), message.rx, message.low_power, message.request_ack, reply);
}

// Undoes a partial enable: the controllers off, the calibration reference returned, the power down.
void NvTegraDsi::undo_enable(bool mipi_held) {
  NvTegraDsi* slave = config_.slave;
  if (powered_) disable_controller();
  if (slave && slave->powered_) slave->disable_controller();
  if (mipi_held) config_.mipi->put();
  if (slave) slave->power_down();
  power_down();
  video_running_ = false;
}

int NvTegraDsi::enable_locked(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraDsiDevice& device, INvTegraDsiPanel* panel) {
  NvTegraDsi* slave = config_.slave;
  const bool ganged_link = slave != nullptr;
  if (dc.nvdisplay() || !dc.enabled() || dc.pipe() > 1) [[unlikely]] return E::kEinval;
  if (device.lanes == 0 || device.lanes > 4 || static_cast<uint32_t>(device.format) > 3 || static_cast<uint32_t>(device.mode) > 2) [[unlikely]] {
    fail("device not supported");
    return E::kEinval;
  }
  if (mode.clock_khz == 0 || mode.interlaced || (ganged_link && (mode.hdisplay & 1) != 0)) [[unlikely]] {
    fail("mode not supported");
    return E::kEinval;
  }
  const uint32_t lanes = device.lanes * (ganged_link ? 2 : 1);
  const Optional<NvTegraDsiClock> clock = dsi_clock(uint64_t{mode.clock_khz} * 1000, device.format, lanes);
  if (!clock.has_value() || !dsi_lengths(mode, device.format, device.mode, ganged_link).has_value() ||
      !dphy_timing_valid(dphy_timing(clock.value().period_ns), clock.value().period_ns)) [[unlikely]] {
    fail("mode not supported");
    return E::kEinval;
  }
  dc_ = &dc;
  panel_ = panel;
  mode_ = mode;
  device_ = device;
  clock_ = clock.value();
  if (slave) {
    slave->mode_ = mode;
    slave->device_ = device;
    slave->clock_ = clock.value();
  }
  // 1. Resume; the pads; their calibration.
  int error = power_up();
  if (error != 0) [[unlikely]] return error;
  if (slave) {
    error = slave->power_up();
    if (error != 0) [[unlikely]] {
      power_down();
      fail("slave power failed");
      return error;
    }
  }
  program_pads();
  if (slave) slave->program_pads();
  bool mipi_held = false;
  if (chip_->mipi_calibration) {
    error = config_.mipi->get();
    if (error == 0) {
      mipi_held = true;
      error = config_.mipi->calibrate(config_.mipi_pads | (slave ? slave->config_.mipi_pads : 0));
    }
    if (error != 0) [[unlikely]] {
      undo_enable(mipi_held);
      fail("pad calibration failed");
      return error;
    }
  }
  // 2. Left on by the boot loader: off first, or the panel's commands are not sent correctly (16).
  if (read(DSI_POWER_CONTROL) & DSI_POWER_CONTROL_::DSI_POWER_CONTROL_ENABLE) disable_controller();
  if (slave && (slave->read(DSI_POWER_CONTROL) & DSI_POWER_CONTROL_::DSI_POWER_CONTROL_ENABLE)) slave->disable_controller();
  // 3.
  program_timing();
  if (slave) slave->program_timing();
  // 4.
  NvTegraDsiLink link(*this, 0);
  if (panel) {
    error = panel->prepare(link);
    if (error != 0) [[unlikely]] {
      undo_enable(mipi_held);
      fail("panel prepare failed");
      return error;
    }
  }
  // 5.
  const uint32_t half = mode.hdisplay / 2;
  configure(dc.pipe(), 0, half);
  if (slave) slave->configure(dc.pipe(), half, half);
  video_running_ = true;
  // 6.
  dc.locked([](NvTegraDc& d) {
    d.write(dc_reg::DC_DISP_DISP_WIN_OPTIONS, d.read(dc_reg::DC_DISP_DISP_WIN_OPTIONS) | dc_reg::DC_DISP_DISP_WIN_OPTIONS_::DSI_ENABLE);
    d.commit_general();
  });
  // 7.
  write(DSI_POWER_CONTROL, DSI_POWER_CONTROL_::DSI_POWER_CONTROL_ENABLE);
  if (slave) slave->write(DSI_POWER_CONTROL, DSI_POWER_CONTROL_::DSI_POWER_CONTROL_ENABLE);
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  if (slave) __atomic_store_n(&slave->enabled_, true, __ATOMIC_RELEASE);
  // The panel's display-on commands, with the video running.
  if (panel) {
    error = panel->enable(link);
    if (error != 0) [[unlikely]] {
      (void)disable_locked(false);   // never enabled: its disable is skipped, it is still unprepared
      fail("panel enable failed");
      return error;
    }
  }
  (void)status_.assign(ganged_link ? "running (ganged)" : "running");
  return 0;
}

int NvTegraDsi::enable(NvTegraDc& dc, const NvTegraMode& mode, const NvTegraDsiDevice& device, INvTegraDsiPanel* panel) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (enabled_ || sleeping_ || master_) [[unlikely]] return E::kEbusy;
  if (config_.slave) {
    kernel::ScopedMutex slave_guard(config_.slave->mutex_);
    return enable_locked(dc, mode, device, panel);
  }
  return enable_locked(dc, mode, device, panel);
}

// 12.9 disable. `panel_enabled` false (the panel's enable failed): its disable is skipped, but it is still unprepared.
int NvTegraDsi::disable_locked(bool panel_enabled) {
  NvTegraDsi* slave = config_.slave;
  NvTegraDsiLink link(*this, 0);
  if (panel_ && panel_enabled) panel_->disable(link);
  write(DSI_CONTROL, read(DSI_CONTROL) & ~ctl::DSI_CONTROL_VIDEO_ENABLE);
  if (slave) slave->write(DSI_CONTROL, slave->read(DSI_CONTROL) & ~ctl::DSI_CONTROL_VIDEO_ENABLE);
  video_running_ = false;
  if (dc_ && dc_->enabled()) {
    dc_->locked([](NvTegraDc& d) {
      d.write(dc_reg::DC_DISP_DISP_WIN_OPTIONS, d.read(dc_reg::DC_DISP_DISP_WIN_OPTIONS) & ~dc_reg::DC_DISP_DISP_WIN_OPTIONS_::DSI_ENABLE);
      d.commit_general();
    });
  }
  int result = 0;
  const bool idle = config_.registers->poll32(uint64_t{DSI_STATUS} * 4, st::DSI_STATUS_IDLE, st::DSI_STATUS_IDLE, *config_.time, kIdleTimeoutUs, kPollIntervalUs);
  if (!idle) [[unlikely]] result = E::kEtimedout;
  soft_reset();
  if (slave) slave->soft_reset();
  // The panel's power-down commands need the link, which the soft reset left powered.
  if (panel_) panel_->unprepare(link);
  undo_enable(chip_->mipi_calibration);
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);
  if (slave) __atomic_store_n(&slave->enabled_, false, __ATOMIC_RELEASE);
  if (result != 0) [[unlikely]] fail("not idle before the soft reset");
  else (void)status_.assign("off");
  return result;
}

int NvTegraDsi::disable() {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_ || master_) [[unlikely]] return E::kEinval;
  if (config_.slave) {
    kernel::ScopedMutex slave_guard(config_.slave->mutex_);
    return disable_locked(true);
  }
  return disable_locked(true);
}

void NvTegraDsi::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (sleeping_ || master_) return;
  resume_enabled_ = enabled_;
  if (enabled_) {
    if (config_.slave) {
      kernel::ScopedMutex slave_guard(config_.slave->mutex_);
      (void)disable_locked(true);
    } else {
      (void)disable_locked(true);
    }
  }
  sleeping_ = true;
}

int NvTegraDsi::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!sleeping_) return 0;
  sleeping_ = false;
  if (!resume_enabled_) return 0;
  resume_enabled_ = false;
  if (!dc_) [[unlikely]] return E::kEinval;
  const NvTegraMode mode = mode_;
  const NvTegraDsiDevice device = device_;
  if (config_.slave) {
    kernel::ScopedMutex slave_guard(config_.slave->mutex_);
    return enable_locked(*dc_, mode, device, panel_);
  }
  return enable_locked(*dc_, mode, device, panel_);
}

}  // namespace hardware::nv_tegra
