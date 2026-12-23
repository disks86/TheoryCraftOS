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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

constexpr uint32_t kEnable = 1u;                     // bit 0 of every infoframe control
constexpr uint32_t kVsiMask = 0x00010001u;           // the VSI control's two bits (12.8.2)
constexpr uint32_t kHdmiEnable = 0x40000000u;        // HDMI control bit 30
constexpr uint32_t kG84CtrlMask = 0x5f1f007fu, kGf119CtrlMask = 0x401f007fu;
constexpr uint32_t kGcpClearAvmute = 0x10u, kGcpSetAvmute = 0x01u;
constexpr uint32_t kAcrWord = 0x82000000u;           // GK104+ ACR (12.8.2)
constexpr uint32_t kGenericBusy = 1u << 22, kGenericSentClear = 1u << 23;
constexpr uint32_t kGenericEnableAlwaysVblank = 0x41u;   // enable, run mode always, in vblank, offset 1, size 0 (12.8.3 step 6)
constexpr uint32_t kGenericAudioPriorityLow = 2u;
constexpr uint32_t kGv100VsiZeroWords = 5;           // 0x6f0114 to 0x6f0124

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }

uint32_t byte_at(ConstByteView frame, uint32_t index) { return index < frame.size() ? frame[index] : 0u; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Packing (12.8.1, 12.8.3)

NvEvoStatus nv_evo_pack_infoframe(ConstByteView frame, NvEvoInfoframeWords& out) {
  if (frame.size() < 3 || frame.size() > kNvEvoInfoframeMaxBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  // Little-endian groups of the frame's bytes: [first, last] into one word, low byte first.
  auto word = [&](uint32_t first, uint32_t last) {
    uint32_t w = 0;
    for (uint32_t k = first; k <= last; ++k) w |= byte_at(frame, k) << ((k - first) * 8u);
    return w;
  };
  out.header = word(0, 2);
  out.subpack0_low = word(3, 6);
  out.subpack0_high = word(7, 9);
  out.subpack1_low = word(10, 13);
  out.subpack1_high = word(14, 16);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_pack_generic_infoframe(ConstByteView frame, uint32_t (&out)[kNvEvoGenericSlotWords]) {
  if (frame.size() < 3 || frame.size() > kNvEvoGenericInputMaxBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  // Slot byte s: HB0 to HB2 at 0 to 2, HB3 = 0 at 3, payload byte p (frame byte 3 + p) at 4 + p.
  for (uint32_t w = 0; w < kNvEvoGenericSlotWords; ++w) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      const uint32_t s = w * 4u + b;
      const uint32_t byte = s < 3 ? byte_at(frame, s) : s == 3 ? 0u : byte_at(frame, s - 1u);
      value |= byte << (b * 8u);
    }
    out[w] = value;
  }
  return NvEvoStatus::Ok;
}

NvEvoHdmiForm nv_evo_hdmi_form(const NvEvoChip& chip) {
  using D = NvEvoDisplayImpl;
  if (!chip.has_hdmi) return NvEvoHdmiForm::None;
  switch (chip.display) {
    case D::G84:
    case D::G94:
    case D::Gt200:
    case D::Mcp77: return NvEvoHdmiForm::G84;
    case D::Gt215:
    case D::Mcp89: return NvEvoHdmiForm::Gt215;
    case D::Gf119: return NvEvoHdmiForm::Gf119;
    case D::Gk104:
    case D::Gk110:
    case D::Gm107:
    case D::Gm200:
    case D::Gp100:
    case D::Gp102: return NvEvoHdmiForm::Gk104;
    case D::Gv100:
    case D::Tu102:
    case D::Ga102:
    case D::Ad102: return NvEvoHdmiForm::Gv100;
    case D::Gb202: return NvEvoHdmiForm::Gb202;
    default: return NvEvoHdmiForm::None;
  }
}

NvEvoStatus nv_evo_hdmi_ctrl_value(const NvEvoChip& chip, uint32_t h_total, uint32_t h_display, uint32_t& value) {
  const NvEvoHdmiForm form = nv_evo_hdmi_form(chip);
  if (form == NvEvoHdmiForm::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (h_display == 0 || h_display >= h_total) [[unlikely]] return NvEvoStatus::BadArgument;
  constexpr uint32_t kOverhead = kNvEvoHdmiRekey + 18u, kFieldMax = 0x1fu;
  const uint32_t blank = h_total - h_display;
  uint32_t max_ac = blank > kOverhead ? (blank - kOverhead) / 32u : 0u;
  max_ac = max_ac < kFieldMax ? max_ac : kFieldMax;
  const bool evo1 = form == NvEvoHdmiForm::G84 || form == NvEvoHdmiForm::Gt215;
  value = kHdmiEnable | (evo1 ? 0x1f000000u : 0u) | max_ac << 16 | kNvEvoHdmiRekey;
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Register blocks (12.8.2)

struct NvEvoHdmi::Block {
  uint32_t avi_ctrl = 0, avi_header = 0, avi_subpack = 0;   // four subpack words from avi_subpack
  uint32_t vsi_ctrl = 0, vsi_header = 0, vsi_subpack = 0;   // two subpack words (GV100: then five words written 0)
  uint32_t audio_ctrl = 0;                                  // G84, GT215: control, then +8 / +0xc / +0x10
  uint32_t gcp_ctrl = 0, gcp_data = 0;                      // GF119+
  uint32_t acr = 0;                                         // GK104+: the ACR word
  uint32_t evo1_base = 0;                                   // G84, GT215: the block for 0xd0, 0x68, 0x78
  uint32_t generic = 0;                                     // GB202: the head's SF area (0x6f0000 + h*0x400)
  uint32_t ctrl = 0, ctrl_mask = 0;                         // the HDMI control
};

NvEvoHdmi::NvEvoHdmi(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, bool gsp_rm)
    : bar0_(bar0), time_(time), chip_(chip), form_(nv_evo_hdmi_form(chip)), gsp_(gsp_rm || chip.gsp == NvEvoGsp::Required) {}

uint32_t NvEvoHdmi::heads() const {
  switch (chip_.family) {
    case NvEvoFamily::Evo1: return evo1::kMaxHeads;
    case NvEvoFamily::Evo2: return evo2::kMaxHeads;
    case NvEvoFamily::NvDisplay: return nvd::kMaxHeads;
    default: return 0;
  }
}

uint32_t NvEvoHdmi::sors() const {
  switch (chip_.family) {
    case NvEvoFamily::Evo1: return nv_evo_evo1_sors(chip_);
    case NvEvoFamily::Evo2: return evo2::kMaxSors;
    case NvEvoFamily::NvDisplay: return nvd::kMaxSors;
    default: return 0;
  }
}

NvEvoStatus NvEvoHdmi::block(uint32_t head, uint32_t sor, Block& b) const {
  if (form_ == NvEvoHdmiForm::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (head >= heads() || sor >= sors()) [[unlikely]] return NvEvoStatus::BadArgument;
  switch (form_) {
    case NvEvoHdmiForm::G84:
    case NvEvoHdmiForm::Gt215: {
      // G84: per head at 0x616500 + h*0x800; GT215 to GF116: per SOR at 0x61c500 + i*0x800; the same layout.
      const uint32_t base = form_ == NvEvoHdmiForm::G84 ? 0x616500u + head * 0x800u : 0x61c500u + sor * 0x800u;
      b.audio_ctrl = base;
      b.avi_ctrl = base + 0x20u, b.avi_header = base + 0x28u, b.avi_subpack = base + 0x2cu;
      b.vsi_ctrl = base + 0x3cu, b.vsi_header = base + 0x44u, b.vsi_subpack = base + 0x48u;
      b.evo1_base = base;
      b.ctrl = base + 0xa4u, b.ctrl_mask = kG84CtrlMask;
      return NvEvoStatus::Ok;
    }
    case NvEvoHdmiForm::Gf119: {
      const uint32_t base = 0x616700u + head * 0x800u;
      b.avi_ctrl = base + 0x14u, b.avi_header = base + 0x1cu, b.avi_subpack = base + 0x20u;
      b.vsi_ctrl = base + 0x30u, b.vsi_header = base + 0x38u, b.vsi_subpack = base + 0x3cu;
      b.gcp_ctrl = base + 0xa4u, b.gcp_data = base + 0xacu;
      b.ctrl = base + 0x98u, b.ctrl_mask = kGf119CtrlMask;
      return NvEvoStatus::Ok;
    }
    case NvEvoHdmiForm::Gk104:
    case NvEvoHdmiForm::Gv100:
    case NvEvoHdmiForm::Gb202: {
      const bool gk104 = form_ == NvEvoHdmiForm::Gk104;
      const uint32_t sf = (gk104 ? 0x690000u : 0x6f0000u) + head * 0x400u;
      b.avi_ctrl = sf, b.avi_header = sf + 0x08u, b.avi_subpack = sf + 0x0cu;
      b.vsi_ctrl = sf + 0x100u, b.vsi_header = sf + 0x108u, b.vsi_subpack = sf + 0x10cu;
      const bool gb202 = form_ == NvEvoHdmiForm::Gb202;
      b.gcp_ctrl = sf + (gb202 ? 0x40u : 0xc0u), b.gcp_data = sf + (gb202 ? 0x4cu : 0xccu);
      b.acr = sf + 0x80u;
      b.generic = gb202 ? sf : 0u;
      b.ctrl = (gk104 ? 0x616798u : 0x6165c0u) + head * 0x800u, b.ctrl_mask = kGf119CtrlMask;
      return NvEvoStatus::Ok;
    }
    case NvEvoHdmiForm::None: break;
  }
  return NvEvoStatus::Unsupported;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Infoframe units

NvEvoStatus NvEvoHdmi::write_avi(const Block& b, ConstByteView frame) {
  NvEvoInfoframeWords w;
  if (!frame.empty()) {
    if (const NvEvoStatus s = nv_evo_pack_infoframe(frame, w); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  bar0_.clear_bits32(b.avi_ctrl, kEnable);
  if (frame.empty()) return NvEvoStatus::Ok;
  bar0_.write32(b.avi_header, w.header);
  bar0_.write32(b.avi_subpack + 0x0u, w.subpack0_low);
  bar0_.write32(b.avi_subpack + 0x4u, w.subpack0_high);
  bar0_.write32(b.avi_subpack + 0x8u, w.subpack1_low);
  bar0_.write32(b.avi_subpack + 0xcu, w.subpack1_high);
  bar0_.set_bits32(b.avi_ctrl, kEnable);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoHdmi::write_vendor(const Block& b, ConstByteView frame) {
  if (b.generic != 0) return write_generic_vendor(b, frame);
  NvEvoInfoframeWords w;
  if (!frame.empty()) {
    if (frame.size() > kNvEvoVsiMaxBytes) [[unlikely]] return NvEvoStatus::BadArgument;
    if (const NvEvoStatus s = nv_evo_pack_infoframe(frame, w); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  // G84 to GF119 hold bit 16 while the words are written; GK104 and later clear both bits and enable with bit 0 alone.
  const bool hold = form_ == NvEvoHdmiForm::G84 || form_ == NvEvoHdmiForm::Gt215 || form_ == NvEvoHdmiForm::Gf119;
  bar0_.update32(b.vsi_ctrl, kVsiMask, hold ? 0x00010000u : 0u);
  if (frame.empty()) return NvEvoStatus::Ok;
  bar0_.write32(b.vsi_header, w.header);
  bar0_.write32(b.vsi_subpack + 0x0u, w.subpack0_low);
  bar0_.write32(b.vsi_subpack + 0x4u, w.subpack0_high);
  if (form_ == NvEvoHdmiForm::Gv100) {
    for (uint32_t k = 0; k < kGv100VsiZeroWords; ++k) bar0_.write32(b.vsi_subpack + 0x8u + k * 4u, 0);
  }
  if (hold) {
    bar0_.update32(b.vsi_ctrl, kVsiMask, kVsiMask);
  } else {
    bar0_.set_bits32(b.vsi_ctrl, kEnable);
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoHdmi::write_generic_vendor(const Block& b, ConstByteView frame) {
  uint32_t words[kNvEvoGenericSlotWords] = {};
  if (!frame.empty()) {
    if (const NvEvoStatus s = nv_evo_pack_generic_infoframe(frame, words); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  // Generic infoframe unit 1 of the head (12.8.3): control 0x138, config 0x13c; the data port at 0x3f0 / 0x3f4; misc 0x3f8.
  const uint32_t ctrl = b.generic + 0x138u;
  bar0_.clear_bits32(ctrl, kEnable);
  uint32_t last = 0;
  if (!bar0_.poll32(ctrl, kGenericBusy, 0, time_, kGenericBusyTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return all_ones(last) ? NvEvoStatus::DeviceLost : NvEvoStatus::Timeout;
  }
  if (frame.empty()) return NvEvoStatus::Ok;
  bar0_.set_bits32(ctrl, kGenericSentClear);
  bar0_.write32(b.generic + 0x3f0u, 1u);
  for (const uint32_t w : words) bar0_.write32(b.generic + 0x3f4u, w);
  bar0_.write32(b.generic + 0x13cu, 0);
  bar0_.write32(ctrl, kGenericEnableAlwaysVblank);
  bar0_.write32(b.generic + 0x3f8u, kGenericAudioPriorityLow);
  return NvEvoStatus::Ok;
}

void NvEvoHdmi::write_gcp(const Block& b, uint8_t data) {
  bar0_.clear_bits32(b.gcp_ctrl, kEnable);
  if (form_ == NvEvoHdmiForm::Gb202) {
    bar0_.update32(b.gcp_data, 0xffu, data);   // bits 31:8 carry the deep-colour fields (12.8.3)
  } else {
    bar0_.write32(b.gcp_data, data);
  }
  bar0_.set_bits32(b.gcp_ctrl, kEnable);
}

NvEvoStatus NvEvoHdmi::avi(uint32_t head, uint32_t sor, ConstByteView frame) {
  Block b;
  if (const NvEvoStatus s = block(head, sor, b); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return write_avi(b, frame);
}

NvEvoStatus NvEvoHdmi::vendor(uint32_t head, uint32_t sor, ConstByteView frame) {
  Block b;
  if (const NvEvoStatus s = block(head, sor, b); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return write_vendor(b, frame);
}

NvEvoStatus NvEvoHdmi::gcp(uint32_t head, bool avmute) {
  Block b;
  // The SOR does not choose the GCP block; 0 is a valid SOR on every chip with one.
  if (const NvEvoStatus s = block(head, 0, b); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (b.gcp_ctrl == 0) [[unlikely]] return NvEvoStatus::Unsupported;   // G84 to GF116 have no GCP unit
  const bool avmute_capable = chip_.display >= NvEvoDisplayImpl::Tu102;
  if (avmute && !avmute_capable) [[unlikely]] return NvEvoStatus::Unsupported;
  write_gcp(b, avmute ? kGcpSetAvmute : kGcpClearAvmute);
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Enable and disable (12.8.2)

NvEvoStatus NvEvoHdmi::enable(const NvEvoHdmiSetup& setup) {
  Block b;
  if (const NvEvoStatus s = block(setup.head, setup.sor, b); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (gsp_) [[unlikely]] return NvEvoStatus::GspOwned;
  uint32_t ctrl = 0;
  if (const NvEvoStatus s = nv_evo_hdmi_ctrl_value(chip_, setup.h_total, setup.h_display, ctrl); s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }
  // Check both infoframes before the first write, so that a bad one leaves the hardware as it was.
  NvEvoInfoframeWords scratch;
  if (!setup.avi.empty() && nv_evo_pack_infoframe(setup.avi, scratch) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!setup.vendor.empty() && (setup.vendor.size() > kNvEvoVsiMaxBytes || nv_evo_pack_infoframe(setup.vendor, scratch) != NvEvoStatus::Ok))
      [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  if (all_ones(bar0_.read32(b.ctrl))) [[unlikely]] return NvEvoStatus::DeviceLost;

  if (const NvEvoStatus s = write_avi(b, setup.avi); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (b.audio_ctrl != 0) {
    // The audio infoframe of G84 to GF116: fixed header and payload (12.8.2).
    bar0_.clear_bits32(b.audio_ctrl, kEnable);
    bar0_.write32(b.audio_ctrl + 0x08u, 0x000a0184u);
    bar0_.write32(b.audio_ctrl + 0x0cu, 0x00000071u);
    bar0_.write32(b.audio_ctrl + 0x10u, 0);
    bar0_.set_bits32(b.audio_ctrl, kEnable);
  }
  if (const NvEvoStatus s = write_vendor(b, setup.vendor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (b.gcp_ctrl != 0) write_gcp(b, kGcpClearAvmute);
  if (b.evo1_base != 0) {
    bar0_.update32(b.evo1_base + 0xd0u, 0x00070001u, 0x00010001u);   // spare bits, hardware CTS
    bar0_.update32(b.evo1_base + 0x68u, 0x00010101u, 0);             // ACR control
    bar0_.set_bits32(b.evo1_base + 0x78u, 0x80000000u);              // ACR 0441 enable
    constexpr uint32_t kLookup = 0x61733cu;                          // not per head
    bar0_.set_bits32(kLookup, 0x00100000u);                          // reset
    bar0_.set_bits32(kLookup, 0x10000000u);                          // lookup enable
    bar0_.clear_bits32(kLookup, 0x00100000u);
  }
  if (b.acr != 0) bar0_.write32(b.acr, kAcrWord);
  bar0_.update32(b.ctrl, b.ctrl_mask, ctrl);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoHdmi::disable(uint32_t head, uint32_t sor) {
  Block b;
  if (const NvEvoStatus s = block(head, sor, b); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (gsp_) [[unlikely]] return NvEvoStatus::GspOwned;
  if (all_ones(bar0_.read32(b.ctrl))) [[unlikely]] return NvEvoStatus::DeviceLost;
  bar0_.clear_bits32(b.ctrl, kHdmiEnable);
  bar0_.clear_bits32(b.avi_ctrl, kEnable);
  bar0_.clear_bits32(b.vsi_ctrl, kEnable);
  if (b.audio_ctrl != 0) bar0_.clear_bits32(b.audio_ctrl, kEnable);
  if (b.gcp_ctrl != 0) bar0_.clear_bits32(b.gcp_ctrl, kEnable);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoHdmi::scrambling_check(uint32_t sor) const {
  if (form_ == NvEvoHdmiForm::None || chip_.display < NvEvoDisplayImpl::Gm200) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_) [[unlikely]] return NvEvoStatus::GspOwned;
  if (sor >= sors()) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoHdmi::scrambling(uint32_t sor, uint32_t pixel_khz, bool low_rate_scrambling) {
  if (const NvEvoStatus s = scrambling_check(sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  constexpr uint32_t kHighSpeedKhz = 340000;
  const bool high_speed = pixel_khz > kHighSpeedKhz;
  const uint32_t value = uint32_t{high_speed} << 1 | uint32_t{high_speed || low_rate_scrambling};
  const uint32_t reg = 0x61c5bcu + sor * 0x800u;
  if (all_ones(bar0_.read32(reg))) [[unlikely]] return NvEvoStatus::DeviceLost;
  bar0_.update32(reg, 0x3u, value);
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
