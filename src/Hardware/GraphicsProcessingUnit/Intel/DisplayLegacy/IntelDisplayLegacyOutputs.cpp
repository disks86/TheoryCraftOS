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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOutputs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGmbus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTv.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kPortDetected = 1u << 2;   // SDVO_DETECTED, DP_DETECTED, the HDMI detected bit (sections 5.8, 12.6, 12.12)
constexpr uint32_t kLvdsDetected = 1u << 1;   // LVDS_DETECTED (section 12.14)

// The default GMBUS pin of ports B to D (section 12.15).
constexpr uint8_t kDefaultPin[3] = {static_cast<uint8_t>(GmbusPin::DpB), static_cast<uint8_t>(GmbusPin::DpC), static_cast<uint8_t>(GmbusPin::DpD)};

class Builder {
 public:
  Builder(OutputList& list, const VbtInfo& vbt) : list_(list), vbt_(vbt) {}

  void add(OutputKind kind, uint8_t port, uint32_t output_bit) {
    if (list_.count >= kMaxOutputs) [[unlikely]] return;
    OutputInfo o;
    o.kind = kind;
    o.port = port;
    o.output_bit = output_bit;
    const bool digital = kind == OutputKind::DisplayPort || kind == OutputKind::Edp || kind == OutputKind::Hdmi || kind == OutputKind::Sdvo;
    if (digital) {
      o.aux_port = port;
      if (port >= 1 && port <= 3 && kind != OutputKind::DisplayPort && kind != OutputKind::Edp) o.ddc_pin = kDefaultPin[port - 1];
      if (const Optional<uint8_t> c = child_for(kind, port); c.has_value()) {
        const VbtChild& child = vbt_.children[c.value()];
        o.child = c.value();
        if (child.ddc_pin != 0 && kind != OutputKind::DisplayPort && kind != OutputKind::Edp) o.ddc_pin = child.ddc_pin;
        if (child.aux_port() != kVbtNoValue) o.aux_port = child.aux_port();
        o.hdmi_level_shift = child.hdmi_level_shift;
        o.lane_reversal = child.lane_reversal;
      }
    } else if (kind == OutputKind::Vga) {
      o.ddc_pin = vbt_.crt_ddc_pin;
    } else if (kind == OutputKind::Lvds) {
      o.ddc_pin = static_cast<uint8_t>(GmbusPin::Panel);
    } else if (kind == OutputKind::Dsi) {
      if (const Optional<uint8_t> c = child_for(kind, port); c.has_value()) o.child = c.value();
    }
    list_.outputs[list_.count++] = o;
  }

  // The VBT child of a digital port: an HDMI/DP dvo_port code naming the port (DP A is code 10), or for DSI the MIPI code.
  [[nodiscard]] Optional<uint8_t> child_for(OutputKind kind, uint8_t port) const {
    for (uint8_t i = 0; i < vbt_.child_count; ++i) {
      const VbtChild& c = vbt_.children[i];
      if (kind == OutputKind::Dsi) {
        if (c.is_dsi() && c.dvo_port == vbt::kDvoPortMipia + port) return i;
        continue;
      }
      const bool hdmi_code = c.dvo_port == port;   // DVO_PORT_HDMIA..D are 0 to 3
      const bool dp_code = port == 0 ? c.dvo_port == vbt::kDvoPortDpa : (port <= 3 && c.dvo_port == vbt::kDvoPortDpb + port - 1u);
      if (c.device_type != 0 && !c.is_dsi() && (hdmi_code || dp_code)) return i;
    }
    return {};
  }

  [[nodiscard]] bool has_children() const { return vbt_.child_count != 0 && !vbt_.child_table_unusable; }

  // A child that says what a DDI or Valleyview/Cherryview port carries.
  [[nodiscard]] const VbtChild* port_child(uint8_t port) const {
    const Optional<uint8_t> c = child_for(OutputKind::DisplayPort, port);
    return c.has_value() ? &vbt_.children[c.value()] : nullptr;
  }

 private:
  OutputList& list_;
  const VbtInfo& vbt_;
};

[[nodiscard]] bool vbt_has_lvds(const VbtInfo& vbt) {
  if (vbt.child_count == 0 || vbt.child_table_unusable) return true;   // no list: nothing denies it
  for (const VbtChild& c : vbt.child_view()) {
    const bool lfp = (c.device_type & vbt::kDeviceTypeInternalConnector) != 0 || c.dvo_port == vbt::kDvoPortLvds;
    if (lfp && !c.is_dp() && !c.is_dsi() && !c.is_analog()) return true;   // analog: the integrated TV (DEVICE_TYPE_INT_TV)
  }
  return false;
}

}  // namespace

const char* output_kind_name(OutputKind kind) {
  switch (kind) {
    case OutputKind::Vga: return "VGA";
    case OutputKind::Lvds: return "LVDS";
    case OutputKind::Edp: return "eDP";
    case OutputKind::DisplayPort: return "DP";
    case OutputKind::Hdmi: return "HDMI";
    case OutputKind::Sdvo: return "SDVO";
    case OutputKind::Dvo: return "DVO";
    case OutputKind::Tv: return "TV";
    case OutputKind::Dsi: return "DSI";
  }
  return "?";
}

bool OutputList::has(OutputKind kind, uint8_t port) const {
  for (const OutputInfo& o : view()) {
    if (o.kind == kind && (port == 0xFF || o.port == port)) return true;
  }
  return false;
}

PortStraps read_port_straps(const DisplayIo& io) {
  PortStraps s;
  const Platform p = io.platform();
  const auto bit = [&io](const reg::Reg& r, uint32_t mask) { return (io.read(r) & mask) != 0; };
  if (is_vlv_or_chv(p)) {
    s.hdmi[0] = bit(reg::kVlvHdmib, kPortDetected);
    s.hdmi[1] = bit(reg::kVlvHdmic, kPortDetected);
    s.dp[1] = bit(reg::kVlvDpB, kPortDetected);
    s.dp[2] = bit(reg::kVlvDpC, kPortDetected);
    if (p == Platform::Cherryview) {
      s.hdmi[2] = bit(reg::kChvHdmid, kPortDetected);
      s.dp[3] = bit(reg::kChvDpD, kPortDetected);
    }
  } else if (is_pch_split(p) && !is_ddi(p)) {
    s.lvds = bit(reg::kPchLvds, kLvdsDetected);
    s.hdmi[0] = bit(reg::kPchSdvob, kPortDetected);
    s.hdmi[1] = bit(reg::kPchHdmic, kPortDetected);
    s.hdmi[2] = bit(reg::kPchHdmid, kPortDetected);
    s.dp[0] = bit(reg::kDpA, kPortDetected);
    s.dp[1] = bit(reg::kPchDpB, kPortDetected);
    s.dp[2] = bit(reg::kPchDpC, kPortDetected);
    s.dp[3] = bit(reg::kPchDpD, kPortDetected);
  } else if (is_gmch(p) && display_generation(p) >= 3) {
    s.sdvo[0] = bit(reg::kGen3Sdvob, kPortDetected);
    s.sdvo[1] = bit(reg::kGen3Sdvoc, kPortDetected);
    if (is_g4x(p)) {
      s.dp[1] = bit(reg::kDpB, kPortDetected);
      s.dp[2] = bit(reg::kDpC, kPortDetected);
      s.dp[3] = bit(reg::kDpD, kPortDetected);
    }
  }
  return s;
}

OutputList enumerate_outputs(const Chip& chip, const Capabilities& caps, const Fuses& fuses, const PortStraps& straps, const VbtInfo& vbt) {
  OutputList list;
  if (fuses.display_absent) return list;
  Builder b(list, vbt);
  const Platform p = chip.platform;
  const uint32_t have = caps.outputs;

  // Panels first: the LVDS or eDP panel (or DSI) is the internal output.
  const bool lvds = (have & kOutputLvds) && vbt.int_lvds_support && vbt_has_lvds(vbt) && (!is_pch_split(p) || straps.lvds);
  if (lvds) b.add(OutputKind::Lvds, 0, kOutputLvds);
  if (is_ddi(p)) {
    if ((have & kOutputDdiA) && fuses.ddi_a_present) b.add(OutputKind::Edp, kPortA, kOutputDdiA);
  } else if ((have & kOutputDpA) && straps.dp[0]) {
    b.add(OutputKind::Edp, kPortA, kOutputDpA);
  }
  if (is_vlv_or_chv(p)) {
    for (uint8_t port = 0; port <= 2; port += 2) {
      const uint32_t bit = port == 0 ? kOutputDsiA : kOutputDsiC;
      if ((have & bit) && b.child_for(OutputKind::Dsi, port).has_value()) b.add(OutputKind::Dsi, port, bit);
    }
  }

  // VGA.
  const bool vga_allowed = vbt.int_crt_support && !fuses.crt_disabled;
  if (is_ddi(p)) {
    if (vga_allowed && (have & kOutputVga) && (have & kOutputDdiE) && !fuses.ddi_a_4_lanes) b.add(OutputKind::Vga, 0, kOutputVga);
  } else if (vga_allowed && (have & kOutputVga)) {
    b.add(OutputKind::Vga, 0, kOutputVga);
  }

  // Ports B to D.
  for (uint8_t port = kPortB; port <= kPortD; ++port) {
    const uint8_t i = static_cast<uint8_t>(port - kPortB);
    const uint32_t hdmi_bit = kOutputHdmiB << i, dp_bit = kOutputDpB << i, sdvo_bit = i < 2 ? (kOutputSdvoB << i) : 0u;
    if (is_ddi(p)) {
      const bool present = (port == kPortB && fuses.ddi_b_present) || (port == kPortC && fuses.ddi_c_present) || (port == kPortD && fuses.ddi_d_present);
      if (!present || !(have & (kOutputDdiA << port))) continue;
      const VbtChild* c = b.port_child(port);
      const bool dp = !c || c->is_dp();
      const bool hdmi = !c || c->is_tmds();
      if (dp) b.add(OutputKind::DisplayPort, port, kOutputDdiA << port);
      if (hdmi) b.add(OutputKind::Hdmi, port, kOutputDdiA << port);
    } else if (is_vlv_or_chv(p)) {
      const VbtChild* c = b.port_child(port);
      if (c && c->is_edp() && (have & dp_bit) && straps.dp[port]) {
        b.add(OutputKind::Edp, port, dp_bit);
        continue;
      }
      if ((have & dp_bit) && (straps.dp[port] || (c && c->is_dp()))) b.add(OutputKind::DisplayPort, port, dp_bit);
      if ((have & hdmi_bit) && (straps.hdmi[i] || (c && c->is_tmds()))) b.add(OutputKind::Hdmi, port, hdmi_bit);
    } else if (is_pch_split(p)) {
      if (port == kPortB && (have & kOutputSdvoB) && straps.hdmi[0] && vbt.sdvo[0].valid) b.add(OutputKind::Sdvo, port, kOutputSdvoB);
      else if ((have & hdmi_bit) && straps.hdmi[i]) b.add(OutputKind::Hdmi, port, hdmi_bit);
      if ((have & dp_bit) && straps.dp[port]) b.add(OutputKind::DisplayPort, port, dp_bit);
    } else {
      // GMCH: SDVO B/C (G4x: HDMI on the same registers unless the VBT maps an SDVO chip there), G4x DP B to D.
      if (i < 2 && straps.sdvo[i]) {
        const bool sdvo_chip = !is_g4x(p) || vbt.sdvo[i].valid;
        if (sdvo_chip && (have & sdvo_bit)) b.add(OutputKind::Sdvo, port, sdvo_bit);
        else if (!sdvo_chip && (have & hdmi_bit)) b.add(OutputKind::Hdmi, port, hdmi_bit);
      }
      // (G4x has no HDMI D: only B and C share the SDVO registers.)
      if ((have & dp_bit) && straps.dp[port]) b.add(OutputKind::DisplayPort, port, dp_bit);
    }
  }

  if ((have & kOutputTv) && vbt_tv_present(vbt)) b.add(OutputKind::Tv, 0, kOutputTv);
  for (uint8_t port = 0; port < 3; ++port) {
    const uint32_t bit = kOutputDvoA << port;
    if ((have & bit) && dvo_port_present(chip, port)) b.add(OutputKind::Dvo, port, bit);
  }
  return list;
}

}  // namespace hardware::intel_display_legacy
