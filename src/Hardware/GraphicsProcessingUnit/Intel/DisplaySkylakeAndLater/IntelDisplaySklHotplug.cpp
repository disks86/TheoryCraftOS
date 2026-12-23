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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

using P = Platform;

// Registers of 14.3.2 (offsets from the document; the generated header names some of them differently per PCH).
constexpr uint32_t kPchPortHotplug = 0xC4030, kPchPortHotplug2 = 0xC403C;   // SPT/CNP (and Broxton for A-C)
constexpr uint32_t kShotplugCtlDdi = 0xC4030, kShotplugCtlTc = 0xC4034;     // ICP and later
constexpr uint32_t kTbtHotplugCtl = 0x44030, kTcHotplugCtl = 0x44038;        // versions 11-13
constexpr uint32_t xelpdp_port_hotplug_ctl(uint32_t tc) { return 0x16F270u + 0x200u * tc; }
constexpr uint32_t kSdeIsr = 0xC4000, kDePortIsr = 0x44440;

// PCH_PORT_HOTPLUG per pin A-D: enable bit, status field shift, Broxton invert bit.
struct SptPin {
  uint8_t enable, status_shift, invert;
};
constexpr SptPin kSptPins[4] = {{28, 24, 27}, {4, 0, 3}, {12, 8, 11}, {20, 16, 0xFF}};
constexpr uint32_t kSptStatusMask = (3u << 24) | (3u << 0) | (3u << 8) | (3u << 16);
constexpr uint32_t kSptEnableMask = (1u << 28) | (1u << 4) | (1u << 12) | (1u << 20);
constexpr uint32_t kSptInvertMask = (1u << 27) | (1u << 3) | (1u << 11);
constexpr uint32_t kSpt2Enable = 1u << 4, kSpt2Status = 3u;
// SDE bits of the SPT/CNP pins A-E.
constexpr uint8_t kSptSdeBit[5] = {24, 21, 22, 23, 25};

// The nibble layout of ICP and the version 11-13 north registers: [3] enable, [1] long, [0] short.
constexpr uint32_t kNibbleEnable = 8, kNibbleLong = 2, kNibbleShort = 1, kNibbleStatus = 3;
// XELPDP_PORT_HOTPLUG_CTL bits.
constexpr uint32_t kXeTbtEnable = 1u << 6, kXeTbtLong = 1u << 5, kXeTbtShort = 1u << 4;
constexpr uint32_t kXeDpEnable = 1u << 2, kXeDpLong = 1u << 1, kXeDpShort = 1u << 0;
constexpr uint32_t kXeStatus = kXeTbtLong | kXeTbtShort | kXeDpLong | kXeDpShort;

// SOUTH_CHICKEN1 invert bits.
constexpr uint32_t kInvertDdiAtoD = (1u << 15) | (1u << 16) | (1u << 17) | (1u << 18);
constexpr uint32_t kInvertMtp = (1u << 15) | (1u << 16) | (1u << 17) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26) | (1u << 27) |
                                (1u << 28);
constexpr uint32_t kChassisClkReqMask = 0xFu << 8;

bool spt_like(PchType pch) { return pch == PchType::Spt || pch == PchType::Cnp; }
bool broxton_class(P p) { return p == P::Broxton || p == P::GeminiLake; }
uint32_t nibble_mask(uint32_t pins_from_zero, uint32_t bits) {
  uint32_t mask = 0;
  for (uint32_t n = 0; n < 8; ++n) mask |= ((pins_from_zero >> n) & 1u) ? bits << (4 * n) : 0u;
  return mask;
}
// Every nibble's status bits (so that a read-modify-write of the enables does not clear a pending status).
constexpr uint32_t kAllNibbleStatus = 0x33333333u;

uint8_t tgl_pin(uint8_t port) { return port >= kPortTc1 ? uint8_t(kHpdTc1 + port - kPortTc1) : uint8_t(kHpdA + port); }
uint8_t icl_pin(uint8_t port) { return port >= kPortC ? uint8_t(kHpdTc1 + port - kPortC) : uint8_t(kHpdA + port); }

}  // namespace

uint8_t hpd_pin_of_port(const DisplayInfo& info, PchType pch, uint8_t port) {
  if (port >= kPortCount || !info.has_port(port)) return kHpdNone;
  uint8_t pin;
  const P p = info.platform;
  if (info.version >= 13) {
    if (port >= kPortDXelpd) {
      pin = uint8_t(kHpdD + port - kPortDXelpd);
    } else if (port >= kPortTc1) {
      pin = uint8_t(kHpdTc1 + port - kPortTc1);
    } else {
      const uint8_t tc = port_to_tc(info, port);
      pin = tc != 0xFF ? uint8_t(kHpdTc1 + tc) : uint8_t(kHpdA + port);
    }
  } else if (p == P::Dg1) {
    pin = port >= kPortTc1 ? uint8_t(kHpdC + port - kPortTc1) : uint8_t(kHpdA + port);
  } else if (p == P::RocketLake) {
    pin = pch == PchType::Tgp ? tgl_pin(port) : port >= kPortTc1 ? uint8_t(kHpdC + port - kPortTc1) : uint8_t(kHpdA + port);
  } else if (info.version >= 12) {
    pin = tgl_pin(port);
  } else if (p == P::JasperLake || p == P::ElkhartLake) {
    pin = port == kPortD ? uint8_t(kHpdA) : pch == PchType::Tgp ? icl_pin(port) : uint8_t(kHpdA + port);
  } else if (info.version == 11) {
    pin = icl_pin(port);
  } else if (info.version == 9 && p != P::Broxton) {
    pin = pch == PchType::Tgp ? icl_pin(port) : uint8_t(kHpdA + port);
  } else {
    pin = uint8_t(kHpdA + port);
  }
  return pin < kHpdCount ? pin : uint8_t(kHpdNone);
}

uint32_t hpd_sde_bits(const DisplayInfo& info, PchType pch, uint32_t pins) {
  (void)info;
  uint32_t bits = 0;
  if (spt_like(pch)) {
    for (uint32_t n = 0; n < 5; ++n) bits |= ((pins >> n) & 1u) ? 1u << kSptSdeBit[n] : 0u;
    return bits;
  }
  if (!pch_at_least(pch, PchType::Icp)) return 0;
  const uint32_t tc_base = pch == PchType::Dg2 ? 25u : 24u;
  for (uint32_t n = 0; n < 5; ++n) bits |= ((pins >> n) & 1u) ? 1u << (16 + n) : 0u;
  for (uint32_t t = 0; t < 6 && tc_base + t < 31; ++t) bits |= ((pins >> (kHpdTc1 + t)) & 1u) ? 1u << (tc_base + t) : 0u;
  return bits;
}

uint32_t hpd_pins_of_sde(const DisplayInfo& info, PchType pch, uint32_t bits) {
  uint32_t pins = 0;
  for (uint32_t pin = 0; pin < kHpdCount; ++pin) pins |= (hpd_sde_bits(info, pch, 1u << pin) & bits) ? 1u << pin : 0u;
  return pins;
}

uint32_t hpd_de_port_bits(const DisplayInfo& info, uint32_t pins) {
  if (!broxton_class(info.platform)) return 0;
  return (pins & 7u) << 3;
}

uint32_t hpd_pins_of_de_port(const DisplayInfo& info, uint32_t bits) {
  if (!broxton_class(info.platform)) return 0;
  return (bits >> 3) & 7u;
}

uint32_t hpd_de_hpd_bits(const DisplayInfo& info, uint32_t pins) {
  if (info.version < 11 || info.version > 13) return 0;
  const uint32_t tc = (pins >> kHpdTc1) & 0x3Fu;
  return (tc << 16) | tc;
}

uint32_t hpd_pica_bits(const DisplayInfo& info, uint32_t pins) {
  if (info.version < 14) return 0;
  const uint32_t tc = (pins >> kHpdTc1) & 0xFu;
  return (tc << 16) | tc;
}

uint32_t hpd_pins_of_tc(uint32_t bits) { return (((bits >> 16) | bits) & 0x3Fu) << kHpdTc1; }

bool IntelDisplaySklHotplug::south_icp() const { return pch_at_least(pch_, PchType::Icp); }

void IntelDisplaySklHotplug::enable_spt(uint32_t pins, uint32_t invert) {
  uint32_t enable = 0, inv = 0;
  for (uint32_t n = 0; n < 4; ++n) {
    enable |= ((pins >> n) & 1u) ? 1u << kSptPins[n].enable : 0u;
    inv |= ((invert >> n) & 1u) && kSptPins[n].invert != 0xFF ? 1u << kSptPins[n].invert : 0u;
  }
  const uint32_t old = r_.read32(kPchPortHotplug);
  uint32_t value = (old & ~(kSptStatusMask | kSptEnableMask)) | enable;
  if (broxton_class(info_.platform)) value = (value & ~kSptInvertMask) | inv;
  r_.write32(kPchPortHotplug, value);
  if (spt_like(pch_)) {
    const uint32_t old2 = r_.read32(kPchPortHotplug2);
    r_.write32(kPchPortHotplug2, (old2 & ~(kSpt2Status | kSpt2Enable)) | (((pins >> kHpdE) & 1u) ? kSpt2Enable : 0u));
  }
}

void IntelDisplaySklHotplug::enable_icp(uint32_t pins) {
  if (info_.version < 20) r_.write32(reg::kShpdFilterCnt, kFilterIcp);   // 250 µs; none on the version 20+ south display
  if (pch_ == PchType::Dg1) r_.set_bits32(reg::kSouthChicken1, kInvertDdiAtoD);
  if (pch_ == PchType::Mtl && info_.version < 20) r_.set_bits32(reg::kSouthChicken1, kInvertMtp);
  const uint32_t ddi = nibble_mask(pins & kHpdDdiPins, kNibbleEnable);
  const uint32_t tc = nibble_mask((pins & kHpdTcPins) >> kHpdTc1, kNibbleEnable);
  const uint32_t all_ddi = nibble_mask(kHpdDdiPins, kNibbleEnable), all_tc = nibble_mask(0x3F, kNibbleEnable);
  r_.write32(kShotplugCtlDdi, (r_.read32(kShotplugCtlDdi) & ~(kAllNibbleStatus | all_ddi)) | ddi);
  r_.write32(kShotplugCtlTc, (r_.read32(kShotplugCtlTc) & ~(kAllNibbleStatus | all_tc)) | tc);
}

void IntelDisplaySklHotplug::enable_north(uint32_t pins) {
  const uint32_t tc_pins = (pins & kHpdTcPins) >> kHpdTc1;
  if (info_.version >= 11 && info_.version <= 13) {
    const uint32_t enable = nibble_mask(tc_pins, kNibbleEnable), all = nibble_mask(0x3F, kNibbleEnable);
    r_.write32(kTcHotplugCtl, (r_.read32(kTcHotplugCtl) & ~(kAllNibbleStatus | all)) | enable);
    r_.write32(kTbtHotplugCtl, (r_.read32(kTbtHotplugCtl) & ~(kAllNibbleStatus | all)) | enable);
  } else if (info_.version >= 14) {
    for (uint32_t t = 0; t < 4; ++t) {
      const uint32_t want = ((tc_pins >> t) & 1u) ? kXeTbtEnable | kXeDpEnable : 0u;
      const uint32_t old = r_.read32(xelpdp_port_hotplug_ctl(t));
      r_.write32(xelpdp_port_hotplug_ctl(t), (old & ~(kXeStatus | kXeTbtEnable | kXeDpEnable)) | want);
    }
  }
}

void IntelDisplaySklHotplug::enable_detection(uint32_t pins, uint32_t invert) {
  pins &= (1u << kHpdCount) - 1u;
  if (spt_like(pch_)) {
    if (pch_ == PchType::Cnp) {
      r_.update32(reg::kSouthChicken1, kChassisClkReqMask, kChassisClkReqDuration << 8);   // Wa #1179
      r_.write32(reg::kShpdFilterCnt, kFilterCnp);
    }
    enable_spt(pins, 0);
  } else if (broxton_class(info_.platform)) {
    enable_spt(pins, invert);
  } else if (south_icp()) {
    enable_icp(pins);
  }
  enable_north(pins);
  enabled_ = pins;
}

void IntelDisplaySklHotplug::disable_detection() {
  if (spt_like(pch_) || broxton_class(info_.platform)) {
    enable_spt(0, 0);
  } else if (south_icp()) {
    const uint32_t all_ddi = nibble_mask(kHpdDdiPins, kNibbleEnable), all_tc = nibble_mask(0x3F, kNibbleEnable);
    r_.write32(kShotplugCtlDdi, r_.read32(kShotplugCtlDdi) & ~(kAllNibbleStatus | all_ddi));
    r_.write32(kShotplugCtlTc, r_.read32(kShotplugCtlTc) & ~(kAllNibbleStatus | all_tc));
  }
  enable_north(0);
  enabled_ = 0;
}

HpdPulses IntelDisplaySklHotplug::decode_nibbles(uint32_t offset, uint32_t pins, uint32_t first_pin) {
  HpdPulses out;
  if (pins == 0) return out;
  const uint32_t value = r_.read32(offset);
  r_.write32(offset, value);   // the status bits are write-one-to-clear; the enables are written as they are
  for (uint32_t n = 0; n < 8; ++n) {
    if (!((pins >> n) & 1u)) continue;
    const uint32_t status = (value >> (4 * n)) & kNibbleStatus;
    const uint32_t bit = 1u << (first_pin + n);
    out.long_pins |= (status & kNibbleLong) ? bit : 0u;
    out.short_pins |= (status & kNibbleLong) ? 0u : bit;
  }
  return out;
}

HpdPulses IntelDisplaySklHotplug::decode_sde(uint32_t iir) {
  HpdPulses out;
  const uint32_t pins = hpd_pins_of_sde(info_, pch_, iir);
  if (pins == 0) return out;
  if (spt_like(pch_)) {
    if (pins & 0xFu) {
      const uint32_t value = r_.read32(kPchPortHotplug);
      r_.write32(kPchPortHotplug, value);
      for (uint32_t n = 0; n < 4; ++n) {
        if (!((pins >> n) & 1u)) continue;
        const uint32_t status = (value >> kSptPins[n].status_shift) & 3u;
        out.long_pins |= (status & 2u) ? 1u << n : 0u;
        out.short_pins |= (status & 2u) ? 0u : 1u << n;
      }
    }
    if ((pins >> kHpdE) & 1u) {
      const uint32_t value = r_.read32(kPchPortHotplug2);
      r_.write32(kPchPortHotplug2, value);
      out.long_pins |= (value & 2u) ? 1u << kHpdE : 0u;
      out.short_pins |= (value & 2u) ? 0u : 1u << kHpdE;
    }
    return out;
  }
  const HpdPulses ddi = decode_nibbles(kShotplugCtlDdi, pins & kHpdDdiPins, kHpdA);
  const HpdPulses tc = decode_nibbles(kShotplugCtlTc, (pins & kHpdTcPins) >> kHpdTc1, kHpdTc1);
  out.long_pins = ddi.long_pins | tc.long_pins;
  out.short_pins = ddi.short_pins | tc.short_pins;
  return out;
}

HpdPulses IntelDisplaySklHotplug::decode_de_port(uint32_t iir) {
  HpdPulses out;
  const uint32_t pins = hpd_pins_of_de_port(info_, iir);
  if (pins == 0) return out;
  const uint32_t value = r_.read32(kPchPortHotplug);
  r_.write32(kPchPortHotplug, value);
  for (uint32_t n = 0; n < 3; ++n) {
    if (!((pins >> n) & 1u)) continue;
    const uint32_t status = (value >> kSptPins[n].status_shift) & 3u;
    out.long_pins |= (status & 2u) ? 1u << n : 0u;
    out.short_pins |= (status & 2u) ? 0u : 1u << n;
  }
  return out;
}

HpdPulses IntelDisplaySklHotplug::decode_tc(uint32_t iir) {
  HpdPulses out;
  const uint32_t dp_alt = (iir >> 16) & 0x3Fu, tbt = iir & 0x3Fu;
  if (info_.version >= 11 && info_.version <= 13) {
    const HpdPulses a = decode_nibbles(kTcHotplugCtl, dp_alt, kHpdTc1);
    const HpdPulses b = decode_nibbles(kTbtHotplugCtl, tbt, kHpdTc1);
    out.long_pins = a.long_pins | b.long_pins;
    // A pin whose DP-alt and Thunderbolt sides both fired counts as long if either says so.
    out.short_pins = (a.short_pins | b.short_pins) & ~out.long_pins;
    return out;
  }
  if (info_.version < 14) return out;
  for (uint32_t t = 0; t < 4; ++t) {
    const bool dp = (dp_alt >> t) & 1u, tb = (tbt >> t) & 1u;
    if (!dp && !tb) continue;
    const uint32_t value = r_.read32(xelpdp_port_hotplug_ctl(t));
    r_.write32(xelpdp_port_hotplug_ctl(t), value);
    const bool is_long = (dp && (value & kXeDpLong)) || (tb && (value & kXeTbtLong));
    const uint32_t bit = 1u << (kHpdTc1 + t);
    out.long_pins |= is_long ? bit : 0u;
    out.short_pins |= is_long ? 0u : bit;
  }
  return out;
}

uint32_t IntelDisplaySklHotplug::filter_storm(const HpdPulses& pulses, uint32_t mst_pins, uint64_t now_us, uint32_t* storm) {
  uint32_t deliver = 0, stormed = 0;
  const uint32_t fired = pulses.long_pins | pulses.short_pins;
  for (uint32_t pin = 0; pin < kHpdCount; ++pin) {
    const uint32_t bit = 1u << pin;
    if (!(fired & bit)) continue;
    if (disabled_ & bit) continue;   // masked already; a late event of a disabled pin is dropped
    Storm& s = storm_[pin];
    if (s.count == 0 || now_us - s.window_start_us > kStormWindowUs) {
      s.window_start_us = now_us;
      s.count = 0;
    }
    const bool is_long = (pulses.long_pins & bit) != 0;
    s.count += is_long ? kLongWeight : ((mst_pins & bit) ? 0u : kShortWeight);
    if (s.count > kStormThreshold) {
      disabled_ |= bit;
      s.disabled_at_us = now_us;
      s.count = 0;
      stormed |= bit;
      continue;
    }
    deliver |= bit;
  }
  *storm = stormed;
  return deliver;
}

uint32_t IntelDisplaySklHotplug::reenable_due(uint64_t now_us, uint64_t* next_us) {
  uint32_t again = 0;
  uint64_t next = 0;
  for (uint32_t pin = 0; pin < kHpdCount; ++pin) {
    const uint32_t bit = 1u << pin;
    if (!(disabled_ & bit)) continue;
    const uint64_t due = storm_[pin].disabled_at_us + kStormReenableUs;
    if (now_us >= due) {
      again |= bit;
      continue;
    }
    const uint64_t left = due - now_us;
    next = next == 0 || left < next ? left : next;
  }
  disabled_ &= ~again;
  if (next_us) *next_us = next;
  return again;
}

bool IntelDisplaySklHotplug::live(uint8_t pin) {
  if (pin >= kHpdCount) return false;
  const uint32_t sde = hpd_sde_bits(info_, pch_, 1u << pin);
  if (sde) return (r_.read32(kSdeIsr) & sde) != 0;
  const uint32_t port = hpd_de_port_bits(info_, 1u << pin);
  if (port) return (r_.read32(kDePortIsr) & port) != 0;
  return false;
}

}  // namespace hardware::intel_display_skl
