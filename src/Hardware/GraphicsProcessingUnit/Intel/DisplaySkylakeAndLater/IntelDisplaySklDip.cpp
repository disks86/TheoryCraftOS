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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// 12.16.6, indexed by DipType.
constexpr DipSlot kSlots[] = {
    {0x60220, 32, 0x60240, 1u << 12, 9},    // AVI
    {0, 4, 0, 1u << 16, 9},                 // GCP (one register)
    {0x60260, 32, 0x60280, 1u << 8, 9},     // vendor-specific
    {0x602A0, 32, 0x602C0, 1u << 0, 9},     // SPD
    {0x602E0, 36, 0x60300, 1u << 4, 9},     // gamut metadata
    {0x60320, 36, 0x60344, 1u << 20, 9},    // VSC
    {0x60350, 132, 0x603D4, 1u << 24, 11},  // PPS
    {0x60440, 32, 0, 1u << 28, 10},         // DRM
    {0x60484, 36, 0, 1u << 23, 13},         // Adaptive-Sync
};
static_assert(sizeof(kSlots) / sizeof(kSlots[0]) == uint32_t(DipType::Count));
constexpr uint32_t all_enables() {
  uint32_t bits = 0;
  for (const DipSlot& s : kSlots) bits |= s.enable;
  return bits;
}
}  // namespace

DipSlot dip_slot(DipType type) { return uint32_t(type) < uint32_t(DipType::Count) ? kSlots[uint32_t(type)] : DipSlot{}; }

const char* dip_status_name(DipStatus status) {
  switch (status) {
    case DipStatus::Ok: return "ok";
    case DipStatus::NoSuchTranscoder: return "no such transcoder";
    case DipStatus::NotOnThisVersion: return "packet not available on this version";
    case DipStatus::TooLong: return "packet longer than its buffer";
    case DipStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

bool pack_hdmi_infoframe(uint8_t type, uint8_t version, ConstByteView payload, ByteView out, uint32_t* length) {
  if (payload.size() > 255u || out.size() < 5u || payload.size() > out.size() - 5u) [[unlikely]] return false;
  uint32_t sum = uint32_t(type) + version + uint32_t(payload.size());
  for (const uint8_t byte : payload) sum += byte;
  out[0] = type;
  out[1] = version;
  out[2] = uint8_t(payload.size());
  out[3] = 0;
  out[4] = uint8_t(0x100u - (sum & 0xFFu));
  if (!out.subview(5).copy_from(payload)) [[unlikely]] return false;
  *length = uint32_t(5u + payload.size());
  return true;
}

bool IntelDisplaySklDip::usable(uint8_t transcoder, DipType type, DipStatus* status) const {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] {
    *status = DipStatus::NoSuchTranscoder;
    return false;
  }
  if (uint32_t(type) >= uint32_t(DipType::Count) || info_.version < dip_slot(type).min_version) [[unlikely]] {
    *status = DipStatus::NotOnThisVersion;
    return false;
  }
  return true;
}

DipStatus IntelDisplaySklDip::write(uint8_t transcoder, DipType type, ConstByteView data, bool psr1) {
  DipStatus status = DipStatus::Ok;
  if (!usable(transcoder, type, &status)) [[unlikely]] return status;
  const DipSlot slot = dip_slot(type);
  if (data.size() > slot.size) [[unlikely]] return DipStatus::TooLong;
  const uint32_t ctl_reg = trans_reg(kVideoDipCtl, transcoder);
  uint32_t ctl = r_.read32(ctl_reg);
  if (ctl == kAllOnes) [[unlikely]] return DipStatus::DeviceNotAnswering;
  // 1. Enable off.
  ctl &= ~slot.enable;
  r_.write32(ctl_reg, ctl);
  // 2-3. Data dwords 1.. (zero padded), dword 0 last.
  const auto dword = [&](uint32_t index) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      uint8_t byte = 0;
      if (data.try_get(uint64_t(index) * 4u + b, &byte)) value |= uint32_t(byte) << (8u * b);   // past the data: zero padding
    }
    return value;
  };
  if (slot.data == 0) {
    r_.write32(trans_reg(kVideoDipGcp, transcoder), dword(0));
  } else {
    const uint32_t base = trans_reg(slot.data, transcoder);
    for (uint32_t i = 1; i < slot.size / 4u; ++i) r_.write32(base + 4u * i, dword(i));
    r_.write32(base, dword(0));
  }
  // 4. Enable (VSC: header select 2, unless PSR1 sends it: Wa_14013475917).
  const bool wa_psr1_vsc = type == DipType::Vsc && psr1 && (info_.version == 13 || info_.version == 14);
  if (!wa_psr1_vsc) {
    ctl |= slot.enable;
    if (type == DipType::Vsc) ctl = (ctl & ~kDipVscSelectMask) | kDipVscSelectHwDataSwHeader;
  }
  r_.write32(ctl_reg, ctl);
  return DipStatus::Ok;
}

DipStatus IntelDisplaySklDip::disable(uint8_t transcoder, DipType type) {
  DipStatus status = DipStatus::Ok;
  if (!usable(transcoder, type, &status)) [[unlikely]] return status;
  uint32_t clear = dip_slot(type).enable;
  if (type == DipType::Vsc) clear |= kDipVscSelectMask;
  const uint32_t old = r_.update32(trans_reg(kVideoDipCtl, transcoder), clear, 0);
  if (old == kAllOnes) [[unlikely]] return DipStatus::DeviceNotAnswering;
  return DipStatus::Ok;
}

DipStatus IntelDisplaySklDip::disable_all(uint8_t transcoder) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return DipStatus::NoSuchTranscoder;
  const uint32_t old = r_.update32(trans_reg(kVideoDipCtl, transcoder), all_enables() | kDipVscSelectMask, 0);
  if (old == kAllOnes) [[unlikely]] return DipStatus::DeviceNotAnswering;
  return DipStatus::Ok;
}

uint32_t IntelDisplaySklDip::enabled(uint8_t transcoder) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return 0;
  const uint32_t ctl = r_.read32(trans_reg(kVideoDipCtl, transcoder));
  if (ctl == kAllOnes) [[unlikely]] return 0;
  uint32_t mask = 0;
  for (uint32_t t = 0; t < uint32_t(DipType::Count); ++t) mask |= uint32_t((ctl & kSlots[t].enable) != 0) << t;
  return mask;
}

DipStatus IntelDisplaySklDip::read(uint8_t transcoder, DipType type, ByteView out) {
  DipStatus status = DipStatus::Ok;
  if (!usable(transcoder, type, &status)) [[unlikely]] return status;
  const DipSlot slot = dip_slot(type);
  const uint32_t bytes = out.size() < slot.size ? uint32_t(out.size()) : slot.size;
  for (uint32_t i = 0; i * 4u < bytes; ++i) {
    const uint32_t offset = slot.data == 0 ? trans_reg(kVideoDipGcp, transcoder) : trans_reg(slot.data, transcoder) + 4u * i;
    const uint32_t value = r_.read32(offset);
    if (value == kAllOnes && i == 0 && r_.read32(trans_reg(kVideoDipCtl, transcoder)) == kAllOnes) [[unlikely]] {
      return DipStatus::DeviceNotAnswering;
    }
    for (uint32_t b = 0; b < 4u && i * 4u + b < bytes; ++b) out[i * 4u + b] = uint8_t(value >> (8u * b));
  }
  return DipStatus::Ok;
}

uint32_t IntelDisplaySklDip::gcp_value(uint32_t pipe_bpp, bool sink_deep_color, bool default_phase, bool av_mute) {
  return (pipe_bpp > 24 && sink_deep_color ? kGcpColorIndication : 0u) | (default_phase ? kGcpDefaultPhase : 0u) | (av_mute ? kGcpAvMute : 0u);
}

DipStatus IntelDisplaySklDip::set_transmission_lines(uint8_t transcoder, bool adaptive_sync, uint32_t adaptive_sync_line, uint32_t guardband) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return DipStatus::NoSuchTranscoder;
  if (!info_.at_least(14, 1)) [[unlikely]] return DipStatus::NotOnThisVersion;
  constexpr uint32_t kLineMask = 0x1FFFu;
  if (adaptive_sync) r_.write32(trans_reg(kEmpAsSdpTl, transcoder), adaptive_sync_line & kLineMask);
  if (info_.version >= 35) {
    const uint32_t line = adaptive_sync ? adaptive_sync_line : (guardband > 0 ? guardband - 1u : 0u);
    r_.write32(trans_reg(kCmnSdpTl, transcoder), (1u << 31) | (line & kLineMask));
    r_.write32(trans_reg(kCmnSdpTlStgrCtl, transcoder), (2u << 8) | (1u << 4) | 0u);
  }
  return DipStatus::Ok;
}

}  // namespace hardware::intel_display_skl
