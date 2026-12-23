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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr DvoDeviceSpec kSpecs[kDvoDeviceSpecs] = {
    {DvoChipKind::Sil164, 2, 0x38, DvoType::Tmds, GmbusPin::DpB},
    {DvoChipKind::Ch7xxx, 2, 0x76, DvoType::Tmds, GmbusPin::DpB},
    {DvoChipKind::Ch7xxx, 2, 0x75, DvoType::Tmds, GmbusPin::DpB},   // the CH7010's alternative address
    {DvoChipKind::Ivch, 0, 0x02, DvoType::Lvds, GmbusPin::Ssc},
    {DvoChipKind::Tfp410, 2, 0x38, DvoType::Tmds, GmbusPin::DpB},
    {DvoChipKind::Ch7017, 2, 0x75, DvoType::Lvds, GmbusPin::DpB},
    {DvoChipKind::Ns2501, 1, 0x38, DvoType::Lvds, GmbusPin::DpB},
};

[[nodiscard]] DisplayStatus link(bool ok) { return ok ? DisplayStatus::Ok : DisplayStatus::LinkFailed; }

[[nodiscard]] bool dvo_platform(Platform p) { return p == Platform::I830 || p == Platform::I845G || p == Platform::I85x || p == Platform::I865G; }

}  // namespace

const DvoDeviceSpec& dvo_device_spec(uint32_t index) { return kSpecs[index < kDvoDeviceSpecs ? index : 0]; }

const char* dvo_chip_name(DvoChipKind kind) {
  switch (kind) {
    case DvoChipKind::Sil164: return "SiI164";
    case DvoChipKind::Ch7xxx: return "CH7xxx";
    case DvoChipKind::Ivch: return "IVCH";
    case DvoChipKind::Tfp410: return "TFP410";
    case DvoChipKind::Ch7017: return "CH7017";
    case DvoChipKind::Ns2501: return "NS2501";
  }
  return "unknown";
}

// --- Byte registers

bool DvoRegisters::read(uint8_t reg, uint8_t* value) {
  uint8_t index[1] = {reg};
  uint8_t data[1] = {0};
  II2cBus::Message messages[2] = {{address_, false, ByteView(index)}, {address_, true, ByteView(data)}};
  if (!bus_.transfer(ArrayView<II2cBus::Message>(messages))) [[unlikely]] return false;
  *value = data[0];
  return true;
}

bool DvoRegisters::write(uint8_t reg, uint8_t value) {
  uint8_t bytes[2] = {reg, value};
  II2cBus::Message message{address_, false, ByteView(bytes)};
  return bus_.transfer(ArrayView<II2cBus::Message>(&message, 1));
}

// --- SiI164

bool DvoSil164::probe() {
  uint8_t vendor = 0, device = 0;
  return r_.read(dvo::sil164::kSil164VidLo, &vendor) && vendor == (dvo::sil164::kSil164Vid & 0xFFu) &&
         r_.read(dvo::sil164::kSil164DidLo, &device) && device == (dvo::sil164::kSil164Did & 0xFFu);
}

DisplayStatus DvoSil164::detect(bool* connected) {
  uint8_t value = 0;
  if (!r_.read(dvo::sil164::kSil164Reg9, &value)) [[unlikely]] return DisplayStatus::LinkFailed;
  *connected = (value & dvo::sil164::kSil1649Htplg) != 0;
  return DisplayStatus::Ok;
}

bool DvoSil164::mode_valid(const DisplayMode&) const { return true; }   // the document gives the chip no limit of its own

DisplayStatus DvoSil164::mode_set(const DisplayMode&) {
  return link(r_.write(dvo::sil164::kSil164Reg8, dvo::sil164::kSil1648Ven | dvo::sil164::kSil1648Hen) &&
              r_.write(dvo::sil164::kSil164Reg9, dvo::sil164::kSil1649Tsel) &&
              r_.write(dvo::sil164::kSil164Regc, dvo::sil164::kSil164CPllfRec | dvo::sil164::kSil164CPfen));
}

DisplayStatus DvoSil164::power(bool on) {
  uint8_t value = 0;
  if (!r_.read(dvo::sil164::kSil164Reg8, &value)) [[unlikely]] return DisplayStatus::LinkFailed;
  value = static_cast<uint8_t>(on ? (value | dvo::sil164::kSil1648Pd) : (value & ~dvo::sil164::kSil1648Pd));
  return link(r_.write(dvo::sil164::kSil164Reg8, value));
}

// --- CH7xxx

bool DvoCh7xxx::probe() {
  namespace c = dvo::ch7xxx;
  uint8_t vendor = 0, device = 0;
  if (!r_.read(c::kCh7xxxRegVid, &vendor)) return false;
  const bool known = vendor == c::kCh7011Vid || vendor == c::kCh7010bVid || vendor == c::kCh7009aVid || vendor == c::kCh7009bVid ||
                     vendor == c::kCh7301Vid;
  if (!known || !r_.read(c::kCh7xxxRegDid, &device)) return false;
  // 0x17 for every member; the CH7010 (vendor ID 0x05) reports 0x16.
  if (device != c::kCh7xxxDid && !(device == c::kCh7010Did && vendor == c::kCh7010bVid)) return false;
  vendor_ = vendor;
  return true;
}

DisplayStatus DvoCh7xxx::detect(bool* connected) {
  namespace c = dvo::ch7xxx;
  uint8_t pm = 0, cdet = 0;
  if (!r_.read(c::kCh7xxxPm, &pm)) [[unlikely]] return DisplayStatus::LinkFailed;
  const uint8_t probe = static_cast<uint8_t>((pm & ~c::kCh7xxxPmFpd) | c::kCh7xxxPmDvil | c::kCh7xxxPmDvip);
  const bool ok = r_.write(c::kCh7xxxPm, probe) && r_.read(c::kCh7xxxConnectionDetect, &cdet);
  const bool restored = r_.write(c::kCh7xxxPm, pm);
  if (!ok || !restored) [[unlikely]] return DisplayStatus::LinkFailed;
  *connected = (cdet & c::kCh7xxxCdetDvi) != 0;
  return DisplayStatus::Ok;
}

bool DvoCh7xxx::mode_valid(const DisplayMode& mode) const { return mode.clock_khz <= kMaxClockKhz; }

DisplayStatus DvoCh7xxx::mode_set(const DisplayMode& mode) {
  namespace c = dvo::ch7xxx;
  const bool low = mode.clock_khz <= 65000;
  const uint8_t tvco = low ? 0x23 : 0x2D, tpcp = low ? 0x08 : 0x06, tpd = low ? 0x16 : 0x26, tlpf = low ? 0x60 : 0xA0;
  if (!r_.write(c::kCh7xxxTctl, 0) || !r_.write(c::kCh7xxxTvco, tvco) || !r_.write(c::kCh7xxxTpcp, tpcp) || !r_.write(c::kCh7xxxTpd, tpd) ||
      !r_.write(c::kCh7xxxTpvt, 0x30) || !r_.write(c::kCh7xxxTlpf, tlpf) || !r_.write(c::kCh7xxxTct, 0)) [[unlikely]] {
    return DisplayStatus::LinkFailed;
  }
  uint8_t idf = 0;
  if (!r_.read(c::kCh7xxxIdf, &idf)) [[unlikely]] return DisplayStatus::LinkFailed;
  idf = static_cast<uint8_t>((idf | c::kCh7xxxIdfIbs) & ~(c::kCh7xxxIdfHsp | c::kCh7xxxIdfVsp));
  idf = static_cast<uint8_t>(idf | (mode.hsync_positive ? c::kCh7xxxIdfHsp : 0u) | (mode.vsync_positive ? c::kCh7xxxIdfVsp : 0u));
  return link(r_.write(c::kCh7xxxIdf, idf) && r_.write(c::kCh7xxxDacCntl, 0x08) &&
              r_.write(c::kCh7xxxClockOutput, c::kCh7xxxBcoen | c::kCh7xxxBcoVgaVsync));
}

DisplayStatus DvoCh7xxx::power(bool on) {
  return link(r_.write(dvo::ch7xxx::kCh7xxxPm, on ? 0xC0 : 0x01));
}

// --- TFP410

bool DvoTfp410::probe() {
  namespace t = dvo::tfp410;
  uint8_t v[4] = {};
  if (!r_.read(t::kTfp410VidLo, &v[0]) || !r_.read(t::kTfp410VidHi, &v[1])) return false;
  if ((uint32_t{v[0]} | uint32_t{v[1]} << 8) != t::kTfp410Vid) return false;
  if (!r_.read(t::kTfp410DidLo, &v[2]) || !r_.read(t::kTfp410DidHi, &v[3])) return false;
  return (uint32_t{v[2]} | uint32_t{v[3]} << 8) == t::kTfp410Did;
}

DisplayStatus DvoTfp410::detect(bool* connected) {
  uint8_t value = 0;
  if (!r_.read(dvo::tfp410::kTfp410Ctl2, &value)) [[unlikely]] return DisplayStatus::LinkFailed;
  *connected = (value & dvo::tfp410::kTfp410Ctl2Rsen) != 0;
  return DisplayStatus::Ok;
}

bool DvoTfp410::mode_valid(const DisplayMode&) const { return true; }   // the chip follows its input

DisplayStatus DvoTfp410::mode_set(const DisplayMode&) { return DisplayStatus::Ok; }   // nothing to program: it follows its input

DisplayStatus DvoTfp410::power(bool on) {
  uint8_t value = 0;
  if (!r_.read(dvo::tfp410::kTfp410Ctl1, &value)) [[unlikely]] return DisplayStatus::LinkFailed;
  value = static_cast<uint8_t>(on ? (value | dvo::tfp410::kTfp410Ctl1Pd) : (value & ~dvo::tfp410::kTfp410Ctl1Pd));
  return link(r_.write(dvo::tfp410::kTfp410Ctl1, value));
}

// --- IVCH

bool DvoIvch::read(uint8_t reg, uint16_t* value) {
  uint8_t data[2] = {};
  if (!bus_.read_after_register(address_, reg, ByteView(data))) [[unlikely]] return false;
  *value = static_cast<uint16_t>(data[0] | data[1] << 8);
  return true;
}

bool DvoIvch::write(uint8_t reg, uint16_t value) {
  uint8_t bytes[3] = {reg, static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
  II2cBus::Message message{address_, false, ByteView(bytes)};
  return bus_.transfer(ArrayView<II2cBus::Message>(&message, 1));
}

bool DvoIvch::probe() {
  namespace v = dvo::ivch;
  probed_ = false;
  uint16_t vr00 = 0;
  if (!read(v::kVr00, &vr00) || (vr00 & v::kVr00BaseAddressMask) != address_) return false;
  uint16_t width = 0, height = 0;
  if (!read(v::kVr20, &width) || !read(v::kVr21, &height)) return false;
  for (uint32_t i = 0; i < kBackups; ++i) {
    if (!read(v::kBackupAddresses[i], &saved_[i])) return false;
  }
  panel_width_ = width;
  panel_height_ = height;
  probed_ = true;
  return true;
}

DisplayStatus DvoIvch::reset() {
  if (!probed_) [[unlikely]] return DisplayStatus::WrongState;
  if (!write(dvo::ivch::kVr10, 0)) [[unlikely]] return DisplayStatus::LinkFailed;
  for (uint32_t i = 0; i < kBackups; ++i) {
    if (!write(dvo::ivch::kBackupAddresses[i], saved_[i])) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  return DisplayStatus::Ok;
}

DisplayStatus DvoIvch::detect(bool* connected) {
  *connected = true;   // the chip drives a built-in panel
  return DisplayStatus::Ok;
}

bool DvoIvch::mode_valid(const DisplayMode& mode) const { return mode.clock_khz <= kMaxClockKhz; }

DisplayStatus DvoIvch::mode_set(const DisplayMode& mode) {
  namespace v = dvo::ivch;
  if (const DisplayStatus s = reset(); s != DisplayStatus::Ok) [[unlikely]] return s;
  // The saved VR10 is the last backup.
  const uint16_t vr10 = saved_[kBackups - 1];
  const uint16_t depth = vr10 & v::kVr10InterfaceDepthMask;
  uint16_t vr01 = (depth == v::kVr10Interface1X18 || depth == v::kVr10Interface2X18) ? v::kVr01DitherEnable : 0;
  uint16_t vr40 = v::kVr40StallEnable | v::kVr40VerticalInterpEnable | v::kVr40HorizontalInterpEnable;
  if (mode.hdisplay != panel_width_ || mode.vdisplay != panel_height_) {
    if (mode.hdisplay == 0 || mode.vdisplay == 0 || panel_width_ < 2 || panel_height_ < 2) [[unlikely]] return DisplayStatus::InvalidArgument;
    vr01 |= v::kVr01PanelFitEnable;
    vr40 |= v::kVr40ClockGatingEnable;
    const uint32_t x_ratio = ((uint32_t{mode.hdisplay - 1u} << 16) / (panel_width_ - 1u)) >> 2;
    const uint32_t y_ratio = ((uint32_t{mode.vdisplay - 1u} << 16) / (panel_height_ - 1u)) >> 2;
    // The ratios are 2.14 fixed point: a mode up to four times the panel fits; a larger one cannot be programmed.
    if (x_ratio > 0xFFFFu || y_ratio > 0xFFFFu) [[unlikely]] return DisplayStatus::InvalidArgument;
    if (!write(v::kVr42, static_cast<uint16_t>(x_ratio)) || !write(v::kVr41, static_cast<uint16_t>(y_ratio))) [[unlikely]] {
      return DisplayStatus::LinkFailed;
    }
  }
  return link(write(v::kVr01, vr01) && write(v::kVr40, vr40));
}

DisplayStatus DvoIvch::power(bool on) {
  namespace v = dvo::ivch;
  if (const DisplayStatus s = reset(); s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!write(v::kVr80, on ? 1 : 0)) [[unlikely]] return DisplayStatus::LinkFailed;
  uint16_t vr01 = 0;
  if (!read(v::kVr01, &vr01)) [[unlikely]] return DisplayStatus::LinkFailed;
  constexpr uint16_t kEnables = v::kVr01LcdEnable | v::kVr01DvoEnable;
  vr01 = static_cast<uint16_t>(on ? (vr01 | kEnables) : (vr01 & ~kEnables));
  if (!write(v::kVr01, vr01)) [[unlikely]] return DisplayStatus::LinkFailed;
  bool reached = false;
  for (uint32_t i = 0; i < kPanelPolls && !reached; ++i) {
    uint16_t vr30 = 0;
    if (!read(v::kVr30, &vr30)) [[unlikely]] return DisplayStatus::LinkFailed;
    reached = ((vr30 & v::kVr30PanelOn) != 0) == on;
    if (!reached) time_.delay_us(kPanelPollUs);
  }
  time_.delay_us(kPowerSettleUs);
  return reached ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

// --- CH7017/18/19

bool DvoCh7017::probe() {
  namespace c = dvo::ch7017;
  uint8_t device = 0;
  if (!r_.read(c::kCh7017DeviceId, &device)) return false;
  return device == c::kCh7017DeviceIdValue || device == c::kCh7018DeviceIdValue || device == c::kCh7019DeviceIdValue;
}

DisplayStatus DvoCh7017::detect(bool* connected) {
  *connected = true;   // a built-in LVDS panel
  return DisplayStatus::Ok;
}

bool DvoCh7017::mode_valid(const DisplayMode& mode) const { return mode.clock_khz <= kMaxClockKhz; }

DisplayStatus DvoCh7017::mode_set(const DisplayMode& mode) {
  namespace c = dvo::ch7017;
  if (const DisplayStatus s = power(false); s != DisplayStatus::Ok) [[unlikely]] return s;
  const bool single = mode.clock_khz < 100000;
  const uint8_t outputs = static_cast<uint8_t>(single ? (c::kCh7017LvdsChannelA | c::kCh7017ChargePumpLow)
                                                      : (c::kCh7017LvdsChannelA | c::kCh7017LvdsChannelB | c::kCh7017ChargePumpHigh));
  const uint8_t feedback = static_cast<uint8_t>(c::kCh7017LvdsPllFeedbackDefaultReserved | 2u << c::kCh7017LvdsPllFeedBackDividerShift |
                                                (single ? 13u : 3u) << c::kCh7017LvdsPllFeedForwardDividerShift);
  const uint8_t vco = static_cast<uint8_t>(c::kCh7017LvdsPllVcoDefaultReserved | 2u << c::kCh7017LvdsPllVcoShift |
                                           (single ? 3u : 13u) << c::kCh7017LvdsPllPostScaleDivShift);
  const uint8_t control2 = static_cast<uint8_t>((single ? 1u : 3u) << c::kCh7017LoopFilterShift);
  const uint8_t h_low = static_cast<uint8_t>(mode.hdisplay & 0xFFu), v_low = static_cast<uint8_t>(mode.vdisplay & 0xFFu);
  const uint8_t h_high = static_cast<uint8_t>((mode.hdisplay >> 8) & 7u), v_high = static_cast<uint8_t>((mode.vdisplay >> 8) & 7u);
  const uint8_t writes[9][2] = {
      {c::kCh7017HorizontalActivePixelInput, h_low},
      {c::kCh7017HorizontalActivePixelOutput, h_low},
      {c::kCh7017VerticalActiveLineOutput, v_low},
      {c::kCh7017ActiveInputLineOutput, static_cast<uint8_t>(h_high | v_high << 3)},
      {c::kCh7017LvdsPllVcoControl, vco},
      {c::kCh7017LvdsPllFeedbackDiv, feedback},
      {c::kCh7017LvdsControl2, control2},
      {c::kCh7017OutputsEnable, outputs},
      {c::kCh7017LvdsPowerDown, static_cast<uint8_t>(c::kCh7017LvdsPowerDownDefaultReserved | h_high)},
  };
  for (const auto& w : writes) {
    if (!r_.write(w[0], w[1])) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  return DisplayStatus::Ok;
}

DisplayStatus DvoCh7017::power(bool on) {
  namespace c = dvo::ch7017;
  constexpr uint8_t kDacsAndTvOff = 0x3E;   // DAC0 to DAC3 and the TV block powered down
  uint8_t lvds = 0;
  if (!r_.write(c::kCh7017PowerManagement, kDacsAndTvOff) || !r_.read(c::kCh7017LvdsPowerDown, &lvds)) [[unlikely]] {
    return DisplayStatus::LinkFailed;
  }
  lvds = static_cast<uint8_t>(on ? (lvds & ~c::kCh7017LvdsPowerDownEn) : (lvds | c::kCh7017LvdsPowerDownEn));
  if (!r_.write(c::kCh7017LvdsPowerDown, lvds)) [[unlikely]] return DisplayStatus::LinkFailed;
  time_.delay_us(kPowerSettleUs);
  return DisplayStatus::Ok;
}

// --- NS2501

namespace {

[[nodiscard]] int ns2501_mode_index(const DisplayMode& mode) {
  constexpr uint32_t kClocks[3] = {25175, 40000, 65000};
  for (int i = 0; i < 3; ++i) {
    const dvo::ns2501::Mode& m = dvo::ns2501::kModes[i];
    // The clock within 0.5% (a mode read back from the hardware carries the PLL's rounding).
    const uint32_t diff = mode.clock_khz > kClocks[i] ? mode.clock_khz - kClocks[i] : kClocks[i] - mode.clock_khz;
    if (mode.hdisplay == m.width && mode.vdisplay == m.height && diff * 200u <= kClocks[i]) return i;
  }
  return -1;
}

}  // namespace

bool DvoNs2501::probe() {
  namespace n = dvo::ns2501;
  uint8_t vendor = 0, device = 0;
  return r_.read(n::kNs2501VidLo, &vendor) && vendor == (n::kNs2501Vid & 0xFFu) && r_.read(n::kNs2501DidLo, &device) &&
         device == (n::kNs2501Did & 0xFFu);
}

DisplayStatus DvoNs2501::detect(bool* connected) {
  *connected = true;   // a built-in LVDS panel
  return DisplayStatus::Ok;
}

bool DvoNs2501::mode_valid(const DisplayMode& mode) const { return ns2501_mode_index(mode) >= 0; }

DisplayStatus DvoNs2501::mode_set(const DisplayMode& mode) {
  namespace n = dvo::ns2501;
  const int index = ns2501_mode_index(mode);
  if (index < 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  for (const auto& w : n::kInitialWrites) {
    if (!r_.write(w[0], w[1])) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  for (const auto& w : n::kModeAgnosticWrites) {
    if (!r_.write(w[0], w[1])) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  const n::Mode& m = n::kModes[index];
  auto lo = [](uint32_t v) { return static_cast<uint8_t>(v); };
  auto hi = [](uint32_t v) { return static_cast<uint8_t>(v >> 8); };
  const uint8_t writes[][2] = {
      {n::kNs2501Reg8, lo(m.conf)},     {n::kNs2501Reg1b, lo(m.pll_a)},   {n::kNs2501Reg1c, lo(m.pll_b)},  {n::kNs2501Reg1d, hi(m.pll_b)},
      {n::kNs2501Regc1, lo(m.hstart)},  {n::kNs2501Regc2, hi(m.hstart)},  {n::kNs2501Regc3, lo(m.hstop)},  {n::kNs2501Regc4, hi(m.hstop)},
      {n::kNs2501Regc5, lo(m.vstart)},  {n::kNs2501Regc6, hi(m.vstart)},  {n::kNs2501Regc7, lo(m.vstop)},  {n::kNs2501Regc8, hi(m.vstop)},
      {n::kNs2501Reg80, lo(m.vsync)},   {n::kNs2501Reg81, hi(m.vsync)},   {n::kNs2501Reg82, lo(m.vtotal)}, {n::kNs2501Reg83, hi(m.vtotal)},
      {n::kNs2501Reg98, lo(m.hpos)},    {n::kNs2501Reg99, hi(m.hpos)},    {n::kNs2501Reg8e, lo(m.vpos)},   {n::kNs2501Reg8f, hi(m.vpos)},
      {n::kNs2501Reg9c, lo(m.voffs)},   {n::kNs2501Reg9d, hi(m.voffs)},   {n::kNs2501Regb8, lo(m.hscale)}, {n::kNs2501Regb9, hi(m.hscale)},
      {n::kNs2501Reg10, lo(m.vscale)},  {n::kNs2501Reg11, hi(m.vscale)},  {n::kNs2501Regf9, lo(m.dither)}, {n::kNs2501Reg41, lo(m.syncb)},
      {n::kNs2501Regc0, lo(m.sync)},
  };
  for (const auto& w : writes) {
    if (!r_.write(w[0], w[1])) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  mode_ = index;
  return DisplayStatus::Ok;
}

DisplayStatus DvoNs2501::power(bool on) {
  namespace n = dvo::ns2501;
  if (!on) {
    if (!r_.write(n::kNs2501Reg34, n::kNs250134EnableOutput)) [[unlikely]] return DisplayStatus::LinkFailed;
    time_.delay_us(kBacklightSettleUs);
    if (!r_.write(n::kNs2501Reg8, 0x34)) [[unlikely]] return DisplayStatus::LinkFailed;
    time_.delay_us(kOutputSettleUs);
    return link(r_.write(n::kNs2501Reg34, 0));
  }
  if (mode_ < 0) [[unlikely]] return DisplayStatus::WrongState;
  const n::Mode& m = n::kModes[mode_];
  const uint8_t sync = static_cast<uint8_t>(m.sync), conf = static_cast<uint8_t>(m.conf);
  if (!r_.write(n::kNs2501Regc0, static_cast<uint8_t>(sync | 0x08)) || !r_.write(n::kNs2501Reg41, static_cast<uint8_t>(m.syncb)) ||
      !r_.write(n::kNs2501Reg34, n::kNs250134EnableOutput)) [[unlikely]] {
    return DisplayStatus::LinkFailed;
  }
  time_.delay_us(kOutputSettleUs);
  if (!r_.write(n::kNs2501Reg8, static_cast<uint8_t>(conf | n::kNs25018Bpas))) [[unlikely]] return DisplayStatus::LinkFailed;
  if ((conf & n::kNs25018Bpas) == 0) {
    if (!r_.write(n::kNs2501Reg8, conf)) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  time_.delay_us(kBacklightSettleUs);
  return link(r_.write(n::kNs2501Reg34, n::kNs250134EnableOutput | n::kNs250134EnableBacklight) && r_.write(n::kNs2501Regc0, sync));
}

// --- Probing

IntelDisplayLegacyDvoDevices::IntelDisplayLegacyDvoDevices(const DisplayIo& io, IDvoBus& dpb, IDvoBus& ssc)
    : io_(io),
      dpb_(dpb),
      ssc_(ssc),
      sil164_(dpb, kSpecs[0].address),
      ch7xxx_(dpb, kSpecs[1].address),
      ch7010_(dpb, kSpecs[2].address),
      ivch_(ssc, kSpecs[3].address, io.time()),
      tfp410_(dpb, kSpecs[4].address),
      ch7017_(dpb, kSpecs[5].address, io.time()),
      ns2501_(dpb, kSpecs[6].address, io.time()) {}

IDvoChip* IntelDisplayLegacyDvoDevices::driver_for(uint32_t index) {
  switch (index) {
    case 0: return &sil164_;
    case 1: return &ch7xxx_;
    case 2: return &ch7010_;
    case 3: return &ivch_;
    case 4: return &tfp410_;
    case 5: return &ch7017_;
    case 6: return &ns2501_;
    default: return nullptr;
  }
}

DisplayStatus IntelDisplayLegacyDvoDevices::probe(bool* found) {
  *found = false;
  active_ = nullptr;
  spec_ = nullptr;
  if (!dvo_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  // The NS2501 answers only with the DVO 2x clock running: DPLL_DVO_2X_MODE on every pipe meanwhile.
  const uint32_t pipes = io_.map().pipes();
  uint32_t saved[kMaxPipes] = {};
  for (uint32_t pipe = 0; pipe < pipes && pipe < kMaxPipes; ++pipe) {
    saved[pipe] = io_.read(reg::kDpll, pipe);
    io_.write(reg::kDpll, saved[pipe] | reg::kDpllDvo2XMode, pipe);
    io_.post(reg::kDpll, pipe);
  }
  dpb_.set_bit_banging(true);
  ssc_.set_bit_banging(true);
  for (uint32_t i = 0; i < kDvoDeviceSpecs && active_ == nullptr; ++i) {
    IDvoChip* driver = driver_for(i);
    if (driver != nullptr && driver->probe()) {
      active_ = driver;
      spec_ = &kSpecs[i];
    }
  }
  dpb_.set_bit_banging(false);
  ssc_.set_bit_banging(false);
  for (uint32_t pipe = 0; pipe < pipes && pipe < kMaxPipes; ++pipe) {
    io_.write(reg::kDpll, saved[pipe], pipe);
    io_.post(reg::kDpll, pipe);
  }
  *found = active_ != nullptr;
  return DisplayStatus::Ok;
}

// --- The port

bool dvo_port_present(const Chip& chip, uint8_t port) {
  // The document probes every row on all four platforms (the IVCH on port A sits on i85x laptops too), so every port counts.
  return port < 3 && dvo_platform(chip.platform);
}

uint32_t dvo_port_value(uint32_t current, uint8_t pipe, bool hsync_high, bool vsync_high) {
  namespace p = dvo::port;
  uint32_t value = current & (p::kDvoDedicatedIntEnable | p::kDvoPreserveMask | p::kDvoActDataOrderMask);
  value |= p::kDvoDataOrderFp | p::kDvoBorderEnable | p::kDvoBlankActiveHigh | p::kDvoPipeStall;
  value |= pipe != 0 ? p::kDvoPipeSelMask : 0u;
  value |= (hsync_high ? p::kDvoHsyncActiveHigh : 0u) | (vsync_high ? p::kDvoVsyncActiveHigh : 0u);
  return value;
}

uint32_t dvo_srcdim_value(uint16_t width, uint16_t height) {
  return ((uint32_t{width} << 12) & dvo::port::kDvoSrcdimHorizontalMask) | (uint32_t{height} & dvo::port::kDvoSrcdimVerticalMask);
}

Optional<DisplayMode> dvo_firmware_mode(const DisplayIo& io, uint8_t port, const ReadoutClocks& clocks) {
  if (!dvo_port_present(io.chip(), port)) [[unlikely]] return {};
  const uint32_t value = io.read(reg::kDvo, port);
  if ((value & dvo::port::kDvoEnable) == 0) return {};
  const uint8_t pipe = (value & dvo::port::kDvoPipeSelMask) != 0 ? 1 : 0;
  PipeReadout readout;
  if (read_pipe(io, pipe, clocks, &readout) != DisplayStatus::Ok || !readout.active) return {};
  if (readout.mode.hdisplay == 0 || readout.mode.vdisplay == 0) [[unlikely]] return {};
  return readout.mode;
}

DisplayStatus IntelDisplayLegacyDvoEncoder::pre_enable(const EncoderContext& context) {
  if (!dvo_port_present(io_.chip(), port_)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (context.pipe >= io_.map().pipes() || !chip_.mode_valid(context.mode)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t current = io_.read(reg::kDvo, port_);
  if ((current & dvo::port::kDvoEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  io_.write(reg::kDvoSrcdim, dvo_srcdim_value(context.mode.hdisplay, context.mode.vdisplay), port_);
  io_.write(reg::kDvo, dvo_port_value(current, context.pipe, context.mode.hsync_positive, context.mode.vsync_positive), port_);
  io_.post(reg::kDvo, port_);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDvoEncoder::enable(const EncoderContext& context) {
  if (!dvo_port_present(io_.chip(), port_)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (const DisplayStatus s = chip_.mode_set(context.mode); s != DisplayStatus::Ok) [[unlikely]] return s;
  io_.write(reg::kDvo, io_.read(reg::kDvo, port_) | dvo::port::kDvoEnable, port_);
  io_.post(reg::kDvo, port_);
  if (const DisplayStatus s = chip_.power(true); s != DisplayStatus::Ok) [[unlikely]] {
    io_.write(reg::kDvo, io_.read(reg::kDvo, port_) & ~dvo::port::kDvoEnable, port_);
    io_.post(reg::kDvo, port_);
    return s;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDvoEncoder::disable(const EncoderContext&) {
  if (!dvo_port_present(io_.chip(), port_)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const DisplayStatus s = chip_.power(false);
  io_.write(reg::kDvo, io_.read(reg::kDvo, port_) & ~dvo::port::kDvoEnable, port_);
  io_.post(reg::kDvo, port_);
  return s;
}

DisplayStatus IntelDisplayLegacyDvoEncoder::post_disable(const EncoderContext&) { return DisplayStatus::Ok; }

}  // namespace hardware::intel_display_legacy
