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


#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklConnectors.hpp"

namespace hardware::intel_display_skl {

namespace {

constexpr uint32_t kEdidBlock = 128, kDtdBytes = 18;
constexpr uint32_t kBaseDescriptors = 54;   // the four 18-byte descriptors of block 0
constexpr uint8_t kCtaTag = 0x02;

void append_number(char (&out)[16], const char* stem, uint32_t number) {
  uint32_t n = 0;
  for (; stem[n] != 0 && n < 11; ++n) out[n] = stem[n];
  out[n++] = '-';
  char digits[4] = {};
  uint32_t d = 0;
  do {
    digits[d++] = char('0' + number % 10u);
    number /= 10u;
  } while (number != 0 && d < 3);
  while (d != 0 && n < 15) out[n++] = digits[--d];
  out[n] = 0;
}

// One 18-byte descriptor: a timing when its pixel clock is not 0 and it is progressive and not stereo.
bool descriptor_timing(ConstByteView d, SklEdidTiming* out) {
  if (d.size() < kDtdBytes) [[unlikely]] return false;
  if (d[0] == 0 && d[1] == 0) return false;          // a display descriptor, not a timing
  const uint8_t flags = d[17];
  if ((flags & 0x80u) != 0) return false;            // interlaced
  if ((flags & 0x60u) != 0) return false;            // stereo
  VbtPanelTiming t;
  if (!decode_vbt_dtd(d, &t)) [[unlikely]] return false;
  if (t.hactive == 0 || t.vactive == 0 || t.htotal <= t.hactive || t.vtotal <= t.vactive) return false;
  out->mode = skl_mode_from_dtd(t);
  // Byte 17 [4:3] = 3: digital separate sync, [2] vertical and [1] horizontal polarity positive.
  const bool separate = ((flags >> 3) & 3u) == 3u;
  out->vsync_high = separate && (flags & 0x04u) != 0;
  out->hsync_high = separate && (flags & 0x02u) != 0;
  return true;
}

}  // namespace

const char* skl_output_kind_name(SklOutputKind kind) {
  switch (kind) {
    case SklOutputKind::Edp: return "eDP";
    case SklOutputKind::Dp: return "DP";
    case SklOutputKind::Hdmi: return "HDMI";
    case SklOutputKind::Dvi: return "DVI";
  }
  return "?";
}

uint8_t skl_default_gmbus_pin(const DisplayInfo& info, PchType pch, uint8_t port) {
  const uint8_t tc = port_to_tc(info, port);
  if (info.platform == Platform::Dg1) return port <= kPortD ? uint8_t(port + 1) : 0;
  if (info.platform == Platform::Dg2) return port <= kPortD ? uint8_t(port + 1) : tc == 0 ? 9 : 0;
  if (info.version >= 14 || pch_at_least(pch, PchType::Mtl)) {
    if (tc != 0xFF) return tc < 4 ? uint8_t(9 + tc) : 0;
    return port <= kPortE ? uint8_t(port + 1) : 0;
  }
  if (pch_at_least(pch, PchType::Icp)) {
    if (tc != 0xFF) return tc < 6 ? uint8_t(9 + tc) : 0;
    return port <= kPortC ? uint8_t(port + 1) : 0;
  }
  if (info.platform == Platform::Broxton || info.platform == Platform::GeminiLake) {
    return port == kPortB ? 1 : port == kPortC ? 2 : 0;
  }
  if (pch == PchType::Cnp) return port == kPortB ? 1 : port == kPortC ? 2 : port == kPortD ? 4 : 0;
  if (pch == PchType::Spt) return port == kPortB ? 5 : port == kPortC ? 4 : port == kPortD ? 6 : 0;
  return 0;
}

uint32_t skl_build_connectors(const DisplayInfo& info, PchType pch, ArrayView<const VbtChild> children, ArrayView<SklConnector> out) {
  uint32_t count = 0;
  uint32_t used_ports = 0;
  uint32_t per_kind[4] = {};
  for (uint32_t i = 0; i < children.size() && count < out.size(); ++i) {
    const VbtChild& c = children[i];
    if (c.dsi || c.port == kNoPort || !info.has_port(c.port)) continue;
    if ((used_ports >> c.port) & 1u) continue;   // 8.6.4: one output per DDI
    SklConnector k;
    k.child = uint8_t(i);
    k.port = c.port;
    if (c.is_dp()) {
      k.kind = c.is_edp() ? SklOutputKind::Edp : SklOutputKind::Dp;
      k.dual_mode = !c.is_edp() && c.is_tmds();
    } else if (c.is_hdmi()) {
      k.kind = SklOutputKind::Hdmi;
    } else if (c.is_tmds()) {
      k.kind = SklOutputKind::Dvi;
    } else {
      continue;   // analog or an unknown device type: nothing a DDI drives
    }
    k.type = k.kind == SklOutputKind::Edp ? ConnectorType::Internal
             : k.kind == SklOutputKind::Dp ? ConnectorType::DisplayPort
             : k.kind == SklOutputKind::Hdmi ? ConnectorType::Hdmi
                                             : ConnectorType::Dvi;
    k.aux_channel = c.aux_channel != kNoPort ? c.aux_channel : c.port;
    k.gmbus_pin = c.gmbus_pin;
    k.hpd_pin = hpd_pin_of_port(info, pch, c.port);
    k.tc = port_to_tc(info, c.port);
    k.lane_reversal = c.lane_reversal;
    k.dp_max_lanes = c.dp_max_lanes == 0 ? 4 : c.dp_max_lanes;
    k.dp_max_rate_khz = c.dp_max_link_rate_khz;
    k.hdmi_max_tmds_khz = c.hdmi_max_tmds_khz;
    k.lspcon = c.lspcon;
    const uint32_t kind_index = uint32_t(k.kind);
    append_number(k.name, skl_output_kind_name(k.kind), ++per_kind[kind_index]);
    used_ports |= 1u << c.port;
    out[count++] = k;
  }
  return count;
}

uint32_t skl_refresh_millihz(const ModeTiming& m) {
  const uint64_t frame = uint64_t{m.htotal} * m.vtotal;
  if (frame == 0 || m.clock_khz == 0) [[unlikely]] return 0;
  return uint32_t((uint64_t{m.clock_khz} * 1'000'000u + frame / 2) / frame);
}

ModeTiming skl_mode_from_dtd(const VbtPanelTiming& t) {
  ModeTiming m;
  m.clock_khz = t.clock_khz;
  m.hdisplay = t.hactive, m.hblank_start = t.hactive, m.hblank_end = t.htotal;
  m.hsync_start = t.hsync_start, m.hsync_end = t.hsync_end, m.htotal = t.htotal;
  m.vdisplay = t.vactive, m.vblank_start = t.vactive, m.vblank_end = t.vtotal;
  m.vsync_start = t.vsync_start, m.vsync_end = t.vsync_end, m.vtotal = t.vtotal;
  return m;
}

uint32_t skl_edid_timings(ConstByteView edid, ArrayView<SklEdidTiming> out, uint32_t* preferred) {
  *preferred = 0xFFFFFFFFu;
  uint32_t count = 0;
  if (edid.size() < kEdidBlock) [[unlikely]] return 0;
  auto add = [&](ConstByteView d) {
    SklEdidTiming m;
    if (count < out.size() && descriptor_timing(d, &m)) out[count++] = m;
  };
  const bool first_is_preferred = edid[18] > 1 || edid[19] >= 3 || (edid[24] & 0x02u) != 0;   // EDID 1.3+: always
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t before = count;
    add(edid.subview(kBaseDescriptors + i * kDtdBytes, kDtdBytes));
    if (i == 0 && count > before && first_is_preferred) *preferred = 0;
  }
  const uint32_t blocks = edid.size() / kEdidBlock;
  for (uint32_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag) continue;
    const uint32_t start = block[2];
    if (start < 4 || start > kEdidBlock - kDtdBytes) continue;   // 0: no DTDs; anything else must leave room for one
    for (uint32_t at = start; at + kDtdBytes <= kEdidBlock - 1; at += kDtdBytes) {
      const ConstByteView d = block.subview(at, kDtdBytes);
      if (d[0] == 0 && d[1] == 0) break;   // the padding after the last DTD
      add(d);
    }
  }
  return count;
}

SklHdmiSink skl_edid_hdmi(ConstByteView edid) {
  SklHdmiSink sink;
  const uint32_t blocks = edid.size() / kEdidBlock;
  for (uint32_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag || block[1] < 3) continue;
    const uint32_t end = block[2] == 0 ? 4u : block[2];   // the data block collection runs from byte 4 to the DTD offset
    if (end > kEdidBlock - 1) continue;
    for (uint32_t at = 4; at < end;) {
      const uint8_t header = block[at];
      const uint32_t length = header & 0x1Fu;
      if (at + 1 + length > end) break;   // a block that runs past the collection: stop
      const uint8_t tag = uint8_t(header >> 5);
      if (tag == 3 && length >= 3) {      // vendor-specific data block
        const uint32_t oui = uint32_t{block[at + 1]} | uint32_t{block[at + 2]} << 8 | uint32_t{block[at + 3]} << 16;
        if (oui == 0x000C03u) sink.hdmi = true;
        if (oui == 0xC45DD8u && length >= 6) {
          sink.hdmi = true;
          sink.max_tmds_khz = uint32_t{block[at + 5]} * 5000u;
          sink.scdc = (block[at + 6] & 0x80u) != 0;
        }
      }
      at += 1 + length;
    }
  }
  return sink;
}

}  // namespace hardware::intel_display_skl
