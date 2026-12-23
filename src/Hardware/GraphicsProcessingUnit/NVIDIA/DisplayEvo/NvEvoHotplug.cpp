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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHotplug.hpp"

namespace hardware::nv_evo {

// ---------------------------------------------------------------------------------------------------------------------------------------
// Hot plug (12.13.2)

NvEvoHotplug::NvEvoHotplug(NvEvoGpio& gpio, const INvEvoBios& bios) : gpio_(gpio), bios_(bios) {}

NvEvoStatus NvEvoHotplug::watch(uint32_t connector, uint32_t hpd_index) {
  const uint8_t function = gpio_function::hpd(hpd_index);
  if (connector >= kMaxConnectors || function == gpio_function::kUnused) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoGpioEntry e;
  if (const NvEvoStatus s = NvEvoGpio::find(bios_, function, NvEvoGpio::kAnyLine, e); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = gpio_.set_interrupt(e.line, true, true, true); s != NvEvoStatus::Ok) [[unlikely]] return s;
  watches_[connector] = {true, function, e.line};
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoHotplug::unwatch(uint32_t connector) {
  if (connector >= kMaxConnectors) [[unlikely]] return NvEvoStatus::BadArgument;
  Watch& w = watches_[connector];
  if (!w.active) return NvEvoStatus::Ok;
  w.active = false;
  for (const Watch& other : watches_) {
    if (other.active && other.line == w.line) return NvEvoStatus::Ok;   // the line still serves another connector
  }
  return gpio_.set_interrupt(w.line, true, true, false);
}

NvEvoStatus NvEvoHotplug::connected(uint32_t connector, bool& present) {
  if (connector >= kMaxConnectors || !watches_[connector].active) [[unlikely]] return NvEvoStatus::BadArgument;
  const Watch& w = watches_[connector];
  return gpio_.get(bios_, w.function, w.line, present);
}

NvEvoStatus NvEvoHotplug::decode(const NvEvoGpioEvents& events, uint32_t& changed, uint32_t& present) {
  changed = 0;
  present = 0;
  const uint32_t lines = events.rising | events.falling;
  for (uint32_t c = 0; c < kMaxConnectors; ++c) {
    const Watch& w = watches_[c];
    if (!w.active || w.line >= 32 || ((lines >> w.line) & 1u) == 0) continue;
    bool on = false;
    if (const NvEvoStatus s = gpio_.get(bios_, w.function, w.line, on); s != NvEvoStatus::Ok) [[unlikely]] return s;
    changed |= 1u << c;
    present |= (on ? 1u : 0u) << c;
  }
  return NvEvoStatus::Ok;
}

bool nv_evo_dp_irq_hpd(hardware::IDpcdAux& aux, NvEvoDpIrqStatus& out) {
  uint8_t bytes[6] = {};
  if (!aux.dpcd_read(0x200, ByteView(bytes, 6))) [[unlikely]] return false;
  out = {bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]};
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Backlight (12.12)

namespace {

constexpr uint32_t kNv40Backlight = 0x0015f0;   // PMC bits 20:16
constexpr uint32_t kNv40Mask = 0x001f0000u;
constexpr uint32_t sor_pwm_divider(uint32_t sor) { return 0x61c080u + sor * 0x800u; }
constexpr uint32_t sor_pwm_control(uint32_t sor) { return 0x61c084u + sor * 0x800u; }
constexpr uint32_t kMaxSors = 8;

NvEvoBacklightKind kind_of(const NvEvoChip& chip) {
  using D = NvEvoDisplayImpl;
  switch (chip.display) {
    case D::None: return NvEvoBacklightKind::None;
    case D::Nv04: return chip.chipset >= 0x40 ? NvEvoBacklightKind::Nv40Pmc : NvEvoBacklightKind::None;
    case D::Nv50:
    case D::G84:
    case D::G94:
    case D::Gt200:
    case D::Mcp77: return NvEvoBacklightKind::Nv50Sor;
    default: return NvEvoBacklightKind::Gt215Sor;   // GT215, MCP89 and every later display
  }
}

}  // namespace

NvEvoBacklight::NvEvoBacklight(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t sor, bool gsp_rm)
    : bar0_(bar0), kind_(kind_of(chip)), sor_(sor), gsp_rm_(gsp_rm && chip.display >= NvEvoDisplayImpl::Tu102) {}

NvEvoStatus NvEvoBacklight::usable() const {
  if (kind_ == NvEvoBacklightKind::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm_) [[unlikely]] return NvEvoStatus::GspOwned;
  if (kind_ != NvEvoBacklightKind::Nv40Pmc && sor_ >= kMaxSors) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoBacklight::probe(bool& present) {
  present = false;
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (kind_ == NvEvoBacklightKind::Nv40Pmc) {
    const uint32_t v = bar0_.read32(kNv40Backlight);
    if (v == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
    present = (v & kNv40Mask) != 0;
    return NvEvoStatus::Ok;
  }
  // The SOR forms have no presence bit: whether the panel's backlight is wired to the SOR PWM is the VBIOS's (panel power GPIO and
  // special functions, 12.13.1). The block is there.
  present = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoBacklight::get(uint32_t& level) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  switch (kind_) {
    case NvEvoBacklightKind::Nv40Pmc: {
      const uint32_t v = bar0_.read32(kNv40Backlight);
      if (v == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      level = (v & kNv40Mask) >> 16;
      return NvEvoStatus::Ok;
    }
    case NvEvoBacklightKind::Nv50Sor: {
      const uint32_t v = bar0_.read32(sor_pwm_control(sor_));
      if (v == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      level = ((v & 0x7ffu) * 100u + 512u) / 1025u;
      return NvEvoStatus::Ok;
    }
    case NvEvoBacklightKind::Gt215Sor: {
      const uint32_t div = bar0_.read32(sor_pwm_divider(sor_));
      const uint32_t v = bar0_.read32(sor_pwm_control(sor_));
      if (div == 0xffffffffu || v == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      const uint32_t value = v & 0x00ffffffu;
      // 64-bit: value * 100 can exceed 32 bits for a 24-bit field.
      level = div == 0 || value > div ? 100u : static_cast<uint32_t>((uint64_t(value) * 100u + div / 2u) / div);
      return NvEvoStatus::Ok;
    }
    case NvEvoBacklightKind::None: break;
  }
  return NvEvoStatus::Unsupported;
}

NvEvoStatus NvEvoBacklight::set(uint32_t level) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (level > max_level()) [[unlikely]] return NvEvoStatus::BadArgument;
  switch (kind_) {
    case NvEvoBacklightKind::Nv40Pmc: bar0_.update32(kNv40Backlight, kNv40Mask, level << 16); return NvEvoStatus::Ok;
    case NvEvoBacklightKind::Nv50Sor: bar0_.write32(sor_pwm_control(sor_), 0x80000000u | (level * 1025u / 100u)); return NvEvoStatus::Ok;
    case NvEvoBacklightKind::Gt215Sor: {
      const uint32_t div = bar0_.read32(sor_pwm_divider(sor_));
      if (div == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
      if (div == 0) [[unlikely]] return NvEvoStatus::Unsupported;
      const uint32_t value = static_cast<uint32_t>(uint64_t(level) * div / 100u) & 0x00ffffffu;   // the control's level field is bits 23:0
      bar0_.write32(sor_pwm_control(sor_), 0xc0000000u | value);
      return NvEvoStatus::Ok;
    }
    case NvEvoBacklightKind::None: break;
  }
  return NvEvoStatus::Unsupported;
}

bool nv_evo_edp_aux_backlight(hardware::IDpcdAux& aux, bool& supported) {
  uint8_t caps[2] = {};
  supported = false;
  if (!aux.dpcd_read(0x701, ByteView(caps, 2))) [[unlikely]] return false;
  supported = (caps[0] & 0x02u) != 0 && (caps[1] & 0x04u) != 0;
  return true;
}

}  // namespace hardware::nv_evo
