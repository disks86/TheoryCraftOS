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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpio.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kOutputBit[4] = {0, kOutputHdmiB, kOutputHdmiC, kOutputHdmiD};

// The infoframe unit layouts of section 12.12.
enum class DipLayout : uint8_t { None, G4x, Ibx, Cpt, Vlv, Hsw };

[[nodiscard]] DipLayout dip_layout(const Chip& chip) {
  if (is_ddi(chip.platform)) return DipLayout::Hsw;
  if (is_vlv_or_chv(chip.platform)) return DipLayout::Vlv;
  if (chip.pch == Pch::IbexPeak) return DipLayout::Ibx;
  if (chip.pch == Pch::CougarPoint) return DipLayout::Cpt;
  if (is_g4x(chip.platform)) return DipLayout::G4x;
  return DipLayout::None;
}

constexpr uint32_t kTypeEnables = reg::kVideoDipEnableAvi | reg::kVideoDipEnableVendor | reg::kVideoDipEnableGamut | reg::kVideoDipEnableSpd;
constexpr uint32_t kHswEnables = reg::kVideoDipEnableVscHsw | reg::kVideoDipEnableGcpHsw | reg::kVideoDipEnableAviHsw |
                                 reg::kVideoDipEnableVsHsw | reg::kVideoDipEnableGmpHsw | reg::kVideoDipEnableSpdHsw;
constexpr uint32_t kTypeEnable[4] = {reg::kVideoDipEnableAvi, reg::kVideoDipEnableVendor, reg::kVideoDipEnableGamut, reg::kVideoDipEnableSpd};
constexpr uint32_t kTypeSelect[4] = {reg::kVideoDipSelectAvi, reg::kVideoDipSelectVendor, reg::kVideoDipSelectGamut, reg::kVideoDipSelectSpd};
constexpr uint32_t kHswTypeEnable[4] = {reg::kVideoDipEnableAviHsw, reg::kVideoDipEnableVsHsw, reg::kVideoDipEnableGmpHsw, reg::kVideoDipEnableSpdHsw};
constexpr driver::RegisterField kDipOffset{0, 4};

[[nodiscard]] const reg::Reg& hsw_buffer(InfoframeType type) {
  switch (type) {
    case InfoframeType::Avi: return reg::kHswTvideoDipAviData;
    case InfoframeType::Vendor: return reg::kHswTvideoDipVsData;
    case InfoframeType::Gamut: return reg::kHswTvideoDipGmpData;
    case InfoframeType::Spd: break;
  }
  return reg::kHswTvideoDipSpdData;
}

[[nodiscard]] uint32_t buffer_bytes(DipLayout layout, InfoframeType type) {
  return layout == DipLayout::Hsw && type == InfoframeType::Gamut ? kHswGamutBufferBytes : kInfoframeBufferBytes;
}

// A packet fits its buffer, and an infoframe (type bit 7) sums to zero over its header, checksum and payload.
[[nodiscard]] bool valid_packet(ConstByteView packet, uint32_t limit) {
  if (packet.size() < 4 || packet.size() > limit) [[unlikely]] return false;
  if ((packet[0] & 0x80) == 0) return true;
  uint32_t sum = 0;
  for (uint8_t b : packet) sum += b;
  return (sum & 0xFF) == 0;
}

// The `i`th little-endian word of a packet, zero past its end.
[[nodiscard]] uint32_t packet_word(ConstByteView packet, uint32_t i) {
  uint32_t word = 0;
  for (uint32_t b = 0; b < 4; ++b) {
    uint8_t byte = 0;
    if (packet.try_get(uint64_t{i} * 4 + b, &byte)) word |= uint32_t{byte} << (8 * b);
  }
  return word;
}

struct DipRegs {
  reg::Reg ctl, data, gcp;
  uint32_t index = 0;
  bool port_select = false;
  bool has_gcp = false;
};

[[nodiscard]] Optional<DipRegs> dip_regs(const DisplayIo& io, DipLayout layout, const InfoframeTarget& t) {
  switch (layout) {
    case DipLayout::G4x:
      if (t.port < 1 || t.port > 3) [[unlikely]] return {};
      return DipRegs{reg::kVideoDipCtl, reg::kVideoDipData, reg::kVideoDipCtl, 0, true, false};
    case DipLayout::Ibx:
    case DipLayout::Cpt:
    case DipLayout::Vlv:
      if (t.pipe >= io.map().pipes() || t.port < 1 || t.port > 3) [[unlikely]] return {};
      if (layout == DipLayout::Vlv) return DipRegs{reg::kVlvTvideoDipCtl, reg::kVlvTvideoDipData, reg::kVlvTvideoDipGcp, t.pipe, true, true};
      return DipRegs{reg::kTvideoDipCtl, reg::kTvideoDipData, reg::kTvideoDipGcp, t.pipe, layout == DipLayout::Ibx, true};
    case DipLayout::Hsw:
      if (t.pipe >= io.map().pipes()) [[unlikely]] return {};
      return DipRegs{reg::kHswTvideoDipCtl, reg::kHswTvideoDipAviData, reg::kHswTvideoDipGcp, t.pipe, false, true};
    case DipLayout::None: break;
  }
  return {};
}

[[nodiscard]] uint32_t gcp_value(const GcpSettings& gcp) {
  return (gcp.color_indication ? 4u : 0u) | (gcp.default_phase ? 2u : 0u) | (gcp.av_mute ? 1u : 0u);
}

// The write procedure for G4x, IBX, CPT, Valleyview and Cherryview. `ctl` is the control value so far; returns it with the type on.
uint32_t write_shared_buffer(const DisplayIo& io, const DipRegs& r, uint32_t ctl, InfoframeType type, ConstByteView packet) {
  const uint8_t t = static_cast<uint8_t>(type);
  ctl = (ctl & ~(reg::kVideoDipSelectMask.mask() | kDipOffset.mask() | kTypeEnable[t])) | kTypeSelect[t];
  io.write(r.ctl, ctl, r.index);
  for (uint32_t i = 0; i < kInfoframeBufferBytes / 4; ++i) io.write(r.data, packet_word(packet, i), r.index);
  ctl = (ctl & ~reg::kVideoDipFreqMask.mask()) | kTypeEnable[t] | reg::kVideoDipFreqVsync;
  io.write(r.ctl, ctl, r.index);
  io.post(r.ctl, r.index);
  return ctl;
}

// Haswell/Broadwell: the type's own buffer.
uint32_t write_hsw_buffer(const DisplayIo& io, const DipRegs& r, uint32_t ctl, InfoframeType type, ConstByteView packet) {
  const uint8_t t = static_cast<uint8_t>(type);
  ctl &= ~kHswTypeEnable[t];
  io.write(r.ctl, ctl, r.index);
  const reg::Reg& buffer = hsw_buffer(type);
  for (uint32_t i = 0; i < buffer_bytes(DipLayout::Hsw, type) / 4; ++i) io.write(buffer, packet_word(packet, i), r.index, i);
  ctl |= kHswTypeEnable[t];
  io.write(r.ctl, ctl, r.index);
  io.post(r.ctl, r.index);
  return ctl;
}

[[nodiscard]] bool is_pch_layout(HdmiPortLayout layout) { return layout == HdmiPortLayout::Ibx || layout == HdmiPortLayout::Cpt; }

}  // namespace

// --- Ports and limits

Optional<HdmiPortLayout> hdmi_port_layout(const Chip& chip, uint8_t port) {
  if (port < 1 || port > 3 || (capabilities(chip).outputs & kOutputBit[port]) == 0) [[unlikely]] return {};
  if (chip.platform == Platform::Cherryview) return HdmiPortLayout::Chv;
  if (chip.platform == Platform::Valleyview) return HdmiPortLayout::Vlv;
  if (chip.pch == Pch::IbexPeak) return HdmiPortLayout::Ibx;
  if (chip.pch == Pch::CougarPoint) return HdmiPortLayout::Cpt;
  if (is_g4x(chip.platform)) return HdmiPortLayout::G4x;
  return {};
}

Optional<reg::Reg> hdmi_port_register(const Chip& chip, uint8_t port) {
  const Optional<HdmiPortLayout> layout = hdmi_port_layout(chip, port);
  if (!layout) [[unlikely]] return {};
  switch (*layout) {
    case HdmiPortLayout::G4x: return port == 1 ? reg::kGen3Sdvob : reg::kGen3Sdvoc;
    case HdmiPortLayout::Ibx:
    case HdmiPortLayout::Cpt: return port == 1 ? reg::kPchSdvob : (port == 2 ? reg::kPchHdmic : reg::kPchHdmid);
    case HdmiPortLayout::Vlv:
    case HdmiPortLayout::Chv: return port == 1 ? reg::kVlvHdmib : (port == 2 ? reg::kVlvHdmic : reg::kChvHdmid);
  }
  return {};
}

uint32_t hdmi_max_tmds_khz(Platform platform, uint32_t vbt_limit_khz) {
  const uint8_t gen = display_generation(platform);
  const uint32_t source = is_ddi(platform) ? 300000u : (gen >= 5 ? 225000u : 165000u);
  return vbt_limit_khz != 0 && vbt_limit_khz < source ? vbt_limit_khz : source;
}

HdmiModeCheck hdmi_mode_valid(const Chip& chip, uint32_t pixel_clock_khz, uint32_t bpc, uint32_t vbt_limit_khz) {
  const bool deep_ok = is_ddi(chip.platform) || chip.pch == Pch::IbexPeak || chip.pch == Pch::CougarPoint;
  if (bpc != 8 && !(bpc == 12 && deep_ok)) [[unlikely]] return HdmiModeCheck::WrongBpc;
  const uint64_t tmds = bpc == 12 ? uint64_t{pixel_clock_khz} * 3 / 2 : pixel_clock_khz;
  if (tmds > hdmi_max_tmds_khz(chip.platform, vbt_limit_khz)) [[unlikely]] return HdmiModeCheck::ClockTooHigh;
  return HdmiModeCheck::Ok;
}

Optional<uint32_t> hdmi_port_value(HdmiPortLayout layout, const HdmiPortSettings& s) {
  if (s.bpc != 8 && !(s.bpc == 12 && is_pch_layout(layout))) [[unlikely]] return {};
  uint32_t value = reg::kSdvoEncodingHdmi;
  if (!is_pch_layout(layout) && s.limited_range) value |= reg::kHdmiColorRange16235;
  value |= (s.hsync_high ? reg::kSdvoHsyncActiveHigh : 0u) | (s.vsync_high ? reg::kSdvoVsyncActiveHigh : 0u);
  value |= s.bpc == 12 ? reg::kHdmiColorFormat12bpc : reg::kSdvoColorFormat8bpc;
  if (s.hdmi_sink) value |= reg::kHdmiModeSelectHdmi;
  switch (layout) {
    case HdmiPortLayout::Cpt:
      if (s.pipe > 2) [[unlikely]] return {};
      return value | reg::kSdvoPipeSelMaskCpt.place(s.pipe);
    case HdmiPortLayout::Chv:
      if (s.pipe > 2) [[unlikely]] return {};
      return value | reg::kSdvoPipeSelMaskChv.place(s.pipe);
    case HdmiPortLayout::G4x:
    case HdmiPortLayout::Ibx:
    case HdmiPortLayout::Vlv:
      if (s.pipe > 1) [[unlikely]] return {};
      return value | (s.pipe != 0 ? reg::kSdvoPipeSelMask : 0u);
  }
  return {};
}

// --- Infoframes

DisplayStatus infoframes_set(const DisplayIo& io, const InfoframeTarget& target, const InfoframeSet& set) {
  const DipLayout layout = dip_layout(io.chip());
  const Optional<DipRegs> regs = dip_regs(io, layout, target);
  if (!regs) [[unlikely]] return layout == DipLayout::None ? DisplayStatus::WrongPlatform : DisplayStatus::InvalidArgument;
  const ConstByteView packets[4] = {set.avi, set.vendor, set.gamut, set.spd};
  for (uint8_t t = 0; t < 4; ++t) {
    if (!packets[t].empty() && !valid_packet(packets[t], buffer_bytes(layout, static_cast<InfoframeType>(t)))) [[unlikely]] {
      return DisplayStatus::InvalidArgument;
    }
  }
  if (set.gcp.send && !regs->has_gcp) [[unlikely]] return DisplayStatus::InvalidArgument;

  uint32_t ctl = io.read(regs->ctl, regs->index);
  if (layout == DipLayout::Hsw) {
    ctl &= ~kHswEnables;
    io.write(regs->ctl, ctl, regs->index);
    io.post(regs->ctl, regs->index);
    if (set.gcp.send) {
      io.write(regs->gcp, gcp_value(set.gcp), regs->index);
      ctl |= reg::kVideoDipEnableGcpHsw;
      io.write(regs->ctl, ctl, regs->index);
    }
    for (uint8_t t = 0; t < 4; ++t) {
      if (!packets[t].empty()) ctl = write_hsw_buffer(io, *regs, ctl, static_cast<InfoframeType>(t), packets[t]);
    }
    return DisplayStatus::Ok;
  }
  const uint32_t port = reg::kVideoDipPortMask.place(target.port);
  if (layout == DipLayout::G4x && (ctl & reg::kVideoDipEnable) != 0 && (ctl & reg::kVideoDipPortMask.mask()) != port) [[unlikely]] {
    return DisplayStatus::WrongState;   // the shared unit serves another port
  }
  if (regs->port_select) ctl = (ctl & ~reg::kVideoDipPortMask.mask()) | port;
  ctl = (ctl & ~(kTypeEnables | reg::kVideoDipEnableGcp)) | reg::kVideoDipEnable;
  io.write(regs->ctl, ctl, regs->index);
  io.post(regs->ctl, regs->index);
  if (set.gcp.send) {
    io.write(regs->gcp, gcp_value(set.gcp), regs->index);
    ctl |= reg::kVideoDipEnableGcp;
    io.write(regs->ctl, ctl, regs->index);
  }
  for (uint8_t t = 0; t < 4; ++t) {
    if (!packets[t].empty()) ctl = write_shared_buffer(io, *regs, ctl, static_cast<InfoframeType>(t), packets[t]);
  }
  return DisplayStatus::Ok;
}

DisplayStatus infoframes_off(const DisplayIo& io, const InfoframeTarget& target) {
  const DipLayout layout = dip_layout(io.chip());
  const Optional<DipRegs> regs = dip_regs(io, layout, target);
  if (!regs) [[unlikely]] return layout == DipLayout::None ? DisplayStatus::WrongPlatform : DisplayStatus::InvalidArgument;
  const uint32_t ctl = io.read(regs->ctl, regs->index);
  if (layout == DipLayout::Hsw) {
    io.write(regs->ctl, ctl & ~kHswEnables, regs->index);
    io.post(regs->ctl, regs->index);
    return DisplayStatus::Ok;
  }
  if ((ctl & reg::kVideoDipEnable) == 0) return DisplayStatus::Ok;
  if (layout == DipLayout::G4x && (ctl & reg::kVideoDipPortMask.mask()) != reg::kVideoDipPortMask.place(target.port)) {
    return DisplayStatus::Ok;   // another port's packets: left alone
  }
  io.write(regs->ctl, ctl & ~(reg::kVideoDipEnable | kTypeEnables | reg::kVideoDipEnableGcp), regs->index);
  io.post(regs->ctl, regs->index);
  return DisplayStatus::Ok;
}

bool infoframes_enabled(const DisplayIo& io, const InfoframeTarget& target) {
  const DipLayout layout = dip_layout(io.chip());
  const Optional<DipRegs> regs = dip_regs(io, layout, target);
  if (!regs) [[unlikely]] return false;
  const uint32_t ctl = io.read(regs->ctl, regs->index);
  if (layout == DipLayout::Hsw) return (ctl & kHswEnables) != 0;
  if ((ctl & reg::kVideoDipEnable) == 0) return false;
  return layout != DipLayout::G4x || (ctl & reg::kVideoDipPortMask.mask()) == reg::kVideoDipPortMask.place(target.port);
}

// --- The port

IntelDisplayLegacyHdmiPort::IntelDisplayLegacyHdmiPort(const DisplayIo& io, uint8_t port) : io_(io), port_(port) {
  const Optional<HdmiPortLayout> layout = hdmi_port_layout(io.chip(), port);
  const Optional<reg::Reg> r = hdmi_port_register(io.chip(), port);
  if (layout && r) {
    exists_ = true;
    layout_ = *layout;
    reg_ = *r;
  }
}

bool IntelDisplayLegacyHdmiPort::detected() const { return exists_ && (io_.read(reg_) & reg::kSdvoDetected) != 0; }
bool IntelDisplayLegacyHdmiPort::enabled() const { return exists_ && (io_.read(reg_) & reg::kSdvoEnable) != 0; }

void IntelDisplayLegacyHdmiPort::write_value(uint32_t value) {
  io_.write(reg_, value);
  io_.post(reg_);
}

DisplayStatus IntelDisplayLegacyHdmiPort::prepare(const HdmiPortSettings& settings) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<uint32_t> value = hdmi_port_value(layout_, settings);
  if (!value || settings.pipe >= io_.map().pipes() || settings.pixel_multiplier == 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (enabled()) [[unlikely]] return DisplayStatus::WrongState;
  settings_ = settings;
  value_ = *value;
  write_value(value_);
  prepared_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyHdmiPort::enable() {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!prepared_) [[unlikely]] return DisplayStatus::WrongState;
  const uint32_t on = value_ | reg::kSdvoEnable | (settings_.audio ? reg::kHdmiAudioEnable : 0u);
  switch (layout_) {
    case HdmiPortLayout::Vlv: {
      if (const DisplayStatus s = vlv_phy_pre_encoder_enable(io_, port_, settings_.pipe); s != DisplayStatus::Ok) [[unlikely]] return s;
      if (const DisplayStatus s = vlv_set_signal_level(io_, port_, kVlvHdmiSignalLevel); s != DisplayStatus::Ok) [[unlikely]] return s;
      write_value(on);
      value_ = on;
      return vlv_wait_lanes_ready(io_, port_, 0);
    }
    case HdmiPortLayout::Chv: {
      if (const DisplayStatus s = chv_phy_pre_encoder_enable(io_, port_, 4, settings_.port_clock_khz); s != DisplayStatus::Ok) [[unlikely]] return s;
      if (const DisplayStatus s = chv_set_signal_level(io_, port_, 4, kChvHdmiSignalLevel); s != DisplayStatus::Ok) [[unlikely]] return s;
      write_value(on);
      value_ = on;
      return vlv_wait_lanes_ready(io_, port_, dpio_unused_lanes(4));
    }
    case HdmiPortLayout::G4x:
      write_value(on);
      break;
    case HdmiPortLayout::Ibx:
      // The first write may be lost.
      write_value(on);
      write_value(on);
      if (settings_.bpc == 12 && settings_.pixel_multiplier > 1) {
        write_value(on & ~reg::kSdvoEnable);
        write_value(on);
        write_value(on);
      }
      break;
    case HdmiPortLayout::Cpt:
      if (settings_.bpc == 12) {
        io_.modify(reg::kTransChicken1, 0, reg::kTransChicken1HdmiunitGcDisable, settings_.pipe);
        write_value((on & ~reg::kSdvoColorFormatMask.mask()) | reg::kSdvoColorFormat8bpc);
        write_value(on);
        io_.modify(reg::kTransChicken1, reg::kTransChicken1HdmiunitGcDisable, 0, settings_.pipe);
      } else {
        write_value(on);
      }
      break;
  }
  value_ = on;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyHdmiPort::disable(DisplayInterrupts* irq) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  uint32_t value = io_.read(reg_) & ~(reg::kSdvoEnable | reg::kHdmiAudioEnable);
  write_value(value);
  DisplayStatus result = DisplayStatus::Ok;
  // Ibex Peak: a port left selecting pipe B blocks transcoder A from using it until it was enabled on pipe A once.
  if (layout_ == HdmiPortLayout::Ibx && (value & reg::kSdvoPipeSelMask) != 0) {
    const bool reported = irq != nullptr && irq->underrun_reporting(kPipeA);
    if (irq) {
      (void)irq->set_underrun_reporting(kPipeA, false);
      (void)irq->set_pch_underrun_reporting(kTranscoderA, false);
    }
    value = (value & ~reg::kSdvoPipeSelMask) | reg::kSdvoEnable;
    write_value(value);
    write_value(value);
    value &= ~reg::kSdvoEnable;
    write_value(value);
    result = wait_vblank_if_active(io_, kPipeA);
    if (reported) {
      (void)irq->set_underrun_reporting(kPipeA, true);
      (void)irq->set_pch_underrun_reporting(kTranscoderA, true);
    }
  }
  value_ = value;
  if (prepared_) {
    const DisplayStatus s = infoframes_off(io_, InfoframeTarget{port_, settings_.pipe});
    if (result == DisplayStatus::Ok) result = s;
  }
  if (layout_ == HdmiPortLayout::Vlv) {
    const DisplayStatus s = vlv_phy_post_disable(io_, port_);
    if (result == DisplayStatus::Ok) result = s;
  }
  return result;
}

}  // namespace hardware::intel_display_legacy
