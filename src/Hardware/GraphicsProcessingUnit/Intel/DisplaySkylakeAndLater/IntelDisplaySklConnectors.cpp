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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCtaVics.hpp"

namespace hardware::intel_display_skl {

namespace {

constexpr uint32_t kEdidBlock = 128, kDtdBytes = 18;
constexpr uint32_t kBaseDescriptors = 54;   // the four 18-byte descriptors of block 0
constexpr uint8_t kCtaTag = 0x02, kDisplayIdTag = 0x70;
constexpr uint32_t kDisplayIdHeader = 4, kDisplayIdTimingBytes = 20;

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
    case SklOutputKind::Dsi: return "DSI";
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
  uint32_t per_kind[5] = {};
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
    // 12.5.7: an LSPCON sits between the DDI and an HDMI connector. The DDI runs DisplayPort to the chip (no TMDS of its own), the
    // connector is an HDMI one.
    const bool lspcon = c.lspcon && !c.is_edp() && (c.is_dp() || c.is_hdmi());
    if (lspcon) k.kind = SklOutputKind::Dp, k.dual_mode = false;
    k.type = lspcon ? ConnectorType::Hdmi
             : k.kind == SklOutputKind::Edp ? ConnectorType::Internal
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
    k.lspcon = lspcon;
    const SklOutputKind named = lspcon ? SklOutputKind::Hdmi : k.kind;   // "HDMI-n" for the connector behind an LSPCON
    append_number(k.name, skl_output_kind_name(named), ++per_kind[uint32_t(named)]);
    used_ports |= 1u << c.port;
    out[count++] = k;
  }
  return count;
}

bool skl_build_dsi_connector(const DisplayInfo& info, ArrayView<const VbtChild> children, SklConnector* out) {
  const bool dsi_part = (info.version >= 11 && info.version <= 13) || info.platform == Platform::Broxton || info.platform == Platform::GeminiLake;
  if (!dsi_part) return false;
  for (uint32_t i = 0; i < children.size(); ++i) {
    const VbtChild& c = children[i];
    if (!c.dsi || c.port == kNoPort || !info.has_port(c.port)) continue;
    SklConnector k;
    k.child = uint8_t(i);
    k.port = c.port;
    k.kind = SklOutputKind::Dsi;
    k.type = ConnectorType::Internal;
    k.aux_channel = kNoPort;
    k.gmbus_pin = 0;
    k.hpd_pin = kHpdNone;
    k.tc = 0xFF;
    append_number(k.name, skl_output_kind_name(SklOutputKind::Dsi), 1);
    *out = k;
    return true;
  }
  return false;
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

bool skl_cta_vic_timing(uint8_t vic, SklEdidTiming* out) {
  const uint8_t index = cta::kVicFormat[vic];
  if (index >= cta::kFormatCount) return false;   // reserved, interlaced or not a VIC
  const cta::CtaFormat& f = cta::kFormats[index];
  ModeTiming m;
  m.clock_khz = f.clock_khz;
  m.hdisplay = f.hactive, m.hblank_start = f.hactive, m.hblank_end = f.htotal, m.htotal = f.htotal;
  m.hsync_start = uint32_t{f.hactive} + f.hfront, m.hsync_end = m.hsync_start + f.hsync;
  m.vdisplay = f.vactive, m.vblank_start = f.vactive, m.vblank_end = f.vtotal, m.vtotal = f.vtotal;
  m.vsync_start = uint32_t{f.vactive} + f.vfront, m.vsync_end = m.vsync_start + f.vsync;
  out->mode = m;
  out->hsync_high = f.hsync_high;
  out->vsync_high = f.vsync_high;
  out->source = SklTimingSource::Vic;
  out->vic = vic;
  return true;
}

bool skl_displayid_timing(ConstByteView d, bool type7, uint8_t block_revision, SklEdidTiming* out, bool* preferred) {
  *preferred = false;
  if (d.size() < kDisplayIdTimingBytes) [[unlikely]] return false;
  const uint8_t flags = d[3];
  if ((flags & 0x10u) != 0) return false;               // interlaced
  if (((flags >> 5) & 3u) == 1u) return false;          // stereo only (2: mono or stereo, the viewer's choice)
  auto field = [&](uint32_t at) { return uint32_t{d[at]} | uint32_t{d[at + 1]} << 8; };
  const uint32_t clock = (uint32_t{d[0]} | uint32_t{d[1]} << 8 | uint32_t{d[2]} << 16) + 1u;   // at most 2^24: no overflow below
  const uint32_t hactive = field(4) + 1u, hblank = field(6) + 1u, hfront = (field(8) & 0x7FFFu) + 1u, hsync = field(10) + 1u;
  const uint32_t vactive = field(12) + 1u, vblank = field(14) + 1u, vfront = (field(16) & 0x7FFFu) + 1u, vsync = field(18) + 1u;
  // Sync inside the blanking: front porch plus sync no longer than the blank.
  if (hfront + hsync > hblank || vfront + vsync > vblank) [[unlikely]] return false;
  ModeTiming m;
  m.clock_khz = type7 ? clock : clock * 10u;
  m.hdisplay = hactive, m.hblank_start = hactive, m.htotal = hactive + hblank, m.hblank_end = m.htotal;
  m.hsync_start = hactive + hfront, m.hsync_end = m.hsync_start + hsync;
  m.vdisplay = vactive, m.vblank_start = vactive, m.vtotal = vactive + vblank, m.vblank_end = m.vtotal;
  m.vsync_start = vactive + vfront, m.vsync_end = m.vsync_start + vsync;
  out->mode = m;
  out->hsync_high = (d[9] & 0x80u) != 0;
  out->vsync_high = (d[17] & 0x80u) != 0;
  out->source = SklTimingSource::DisplayId;
  out->vic = 0;
  *preferred = (flags & 0x80u) != 0 && (!type7 || (block_revision & 7u) < 2u);
  return true;
}

namespace {

// The list being built: equal timings are listed once, the capacity is never passed.
struct TimingList {
  ArrayView<SklEdidTiming> out;
  uint32_t count = 0;
  uint32_t preferred = 0xFFFFFFFFu;
  uint32_t native_vic = 0xFFFFFFFFu;
  // Adds `t`; returns its index (also when it was listed before), or 0xFFFFFFFF when the list is full.
  uint32_t add(const SklEdidTiming& t) {
    for (uint32_t i = 0; i < count; ++i) {
      if (out[i].mode == t.mode && out[i].hsync_high == t.hsync_high && out[i].vsync_high == t.vsync_high) return i;
    }
    if (count >= out.size()) return 0xFFFFFFFFu;
    out[count] = t;
    return count++;
  }
};

// The video data blocks of a CTA-861 data block collection (a CTA extension's bytes 4 to its DTD offset, or a DisplayID CTA block's
// payload): each short video descriptor names a VIC; 129-192 are VICs 1-64 marked native.
void cta_video_blocks(ConstByteView collection, TimingList& list) {
  for (uint32_t at = 0; at < collection.size();) {
    const uint8_t header = collection[at];
    const uint32_t length = header & 0x1Fu;
    if (length > collection.size() - at - 1) break;   // a block that runs past the collection: stop
    if ((header >> 5) == 2u) {                         // video data block
      for (const uint8_t svd : collection.subview(at + 1, length)) {
        const bool native = uint32_t(svd - 129u) < 64u;
        SklEdidTiming t;
        if (!skl_cta_vic_timing(native ? uint8_t(svd & 0x7Fu) : svd, &t)) continue;
        const uint32_t index = list.add(t);
        if (native && index != 0xFFFFFFFFu && list.native_vic == 0xFFFFFFFFu) list.native_vic = index;
      }
    }
    at += 1 + length;
  }
}

// A DisplayID section in an EDID extension block (tag 0x70): the header at byte 1 (version, payload bytes, product type, extension
// count), the data blocks from byte 5 (tag, revision, payload bytes, payload), then the section checksum. Type I timings (tag 0x03)
// in version 1.x, type VII (tag 0x22) in version 2.x, 20 bytes each; the CTA DisplayID block (tag 0x81) carries CTA data blocks.
void displayid_section(ConstByteView block, TimingList& list, uint32_t* preferred_displayid) {
  const uint8_t version = block[1];
  const uint32_t bytes = block[2];
  // Header, payload and the section checksum from byte 1, all before the EDID checksum (byte 127).
  if (bytes > kEdidBlock - 2 - kDisplayIdHeader - 1) [[unlikely]] return;
  uint8_t sum = 0;
  for (const uint8_t b : block.subview(1, kDisplayIdHeader + bytes + 1)) sum = uint8_t(sum + b);
  if (sum != 0) [[unlikely]] return;
  const uint32_t major = version >> 4;
  if (major != 1 && major != 2) [[unlikely]] return;
  const ConstByteView payload = block.subview(1 + kDisplayIdHeader, bytes);
  for (uint32_t at = 0; at + 3 <= payload.size();) {
    const uint8_t tag = payload[at], revision = payload[at + 1];
    const uint32_t length = payload[at + 2];
    if (length > payload.size() - at - 3) break;
    const ConstByteView body = payload.subview(at + 3, length);
    const bool type1 = major == 1 && tag == 0x03, type7 = major == 2 && tag == 0x22;
    if ((type1 || type7) && length % kDisplayIdTimingBytes == 0) {
      for (uint32_t d = 0; d < length; d += kDisplayIdTimingBytes) {
        SklEdidTiming t;
        bool marked = false;
        if (!skl_displayid_timing(body.subview(d, kDisplayIdTimingBytes), type7, revision, &t, &marked)) continue;
        const uint32_t index = list.add(t);
        if (marked && index != 0xFFFFFFFFu && *preferred_displayid == 0xFFFFFFFFu) *preferred_displayid = index;
      }
    } else if (major == 2 && tag == 0x81) {
      cta_video_blocks(body, list);
    }
    at += 3 + length;
  }
}

}  // namespace

uint32_t skl_edid_timings(ConstByteView edid, ArrayView<SklEdidTiming> out, uint32_t* preferred) {
  *preferred = 0xFFFFFFFFu;
  if (edid.size() < kEdidBlock) [[unlikely]] return 0;
  TimingList list{out};
  auto add_dtd = [&](ConstByteView d) -> uint32_t {
    SklEdidTiming m;
    return descriptor_timing(d, &m) ? list.add(m) : 0xFFFFFFFFu;
  };
  const bool first_is_preferred = edid[18] > 1 || edid[19] >= 3 || (edid[24] & 0x02u) != 0;   // EDID 1.3+: always
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t index = add_dtd(edid.subview(kBaseDescriptors + i * kDtdBytes, kDtdBytes));
    if (i == 0 && index != 0xFFFFFFFFu && first_is_preferred) list.preferred = index;
  }
  const uint32_t blocks = edid.size() / kEdidBlock;
  // DTDs of the CTA extensions first, then DisplayID, then the VICs (in that order, so a list that fills up keeps the exact timings).
  for (uint32_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag) continue;
    const uint32_t start = block[2];
    if (start < 4 || start > kEdidBlock - kDtdBytes) continue;   // 0: no DTDs; anything else must leave room for one
    for (uint32_t at = start; at + kDtdBytes <= kEdidBlock - 1; at += kDtdBytes) {
      const ConstByteView d = block.subview(at, kDtdBytes);
      if (d[0] == 0 && d[1] == 0) break;   // the padding after the last DTD
      (void)add_dtd(d);
    }
  }
  uint32_t preferred_displayid = 0xFFFFFFFFu;
  for (uint32_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] == kDisplayIdTag) displayid_section(block, list, &preferred_displayid);
  }
  for (uint32_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag || block[1] < 3) continue;   // data blocks from CTA revision 3
    const uint32_t end = block[2] == 0 ? 4u : block[2];   // the data block collection runs from byte 4 to the DTD offset
    if (end < 4 || end > kEdidBlock - 1) [[unlikely]] continue;
    cta_video_blocks(block.subview(4, end - 4), list);
  }
  // The DisplayID CTA blocks (2.x tag 0x81) were read with their section, before the extension VICs.
  *preferred = list.preferred != 0xFFFFFFFFu ? list.preferred : preferred_displayid != 0xFFFFFFFFu ? preferred_displayid : list.native_vic;
  return list.count;
}

SklEdidMso skl_edid_mso(ConstByteView edid) {
  SklEdidMso mso;
  const uint32_t blocks = edid.size() / kEdidBlock;
  for (uint32_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kDisplayIdTag || (block[1] >> 4) != 2u) continue;
    const uint32_t bytes = block[2];
    if (bytes > kEdidBlock - 2 - kDisplayIdHeader - 1) [[unlikely]] continue;
    uint8_t sum = 0;
    for (const uint8_t v : block.subview(1, kDisplayIdHeader + bytes + 1)) sum = uint8_t(sum + v);
    if (sum != 0) [[unlikely]] continue;
    const ConstByteView payload = block.subview(1 + kDisplayIdHeader, bytes);
    for (uint32_t at = 0; at + 3 <= payload.size();) {
      const uint32_t length = payload[at + 2];
      if (length > payload.size() - at - 3) break;
      const ConstByteView body = payload.subview(at + 3, length);
      // Tag 0x7E: vendor specific; the VESA one carries OUI, data structure type, then the MSO byte.
      if (payload[at] == 0x7E && length >= 5 && body[0] == 0x3A && body[1] == 0x02 && body[2] == 0x92) {
        const uint8_t mode = uint8_t((body[4] >> 5) & 3u);
        const uint8_t overlap = uint8_t(body[4] & 0x0Fu);
        mso.streams = mode == 1 ? 2 : mode == 2 ? 4 : 0;   // 3 is reserved: no MSO
        mso.overlap = mso.streams == 0 ? 0 : overlap > 8 ? uint8_t(8) : overlap;
        return mso;
      }
      at += 3 + length;
    }
  }
  return mso;
}

bool skl_mso_full_timing(const ModeTiming& seg, uint8_t links, uint8_t overlap, ModeTiming* full) {
  if (links < 2) [[unlikely]] return false;
  const uint32_t* fields[] = {&seg.hdisplay, &seg.hblank_start, &seg.hblank_end, &seg.hsync_start, &seg.hsync_end, &seg.htotal};
  for (const uint32_t* f : fields) {
    if (*f < overlap || *f - overlap > 0xFFFFu) [[unlikely]] return false;   // the transcoder fields are 16 bits wide at most
  }
  if (seg.clock_khz > 0xFFFFFFFFu / links) [[unlikely]] return false;
  ModeTiming m = seg;
  m.hdisplay = (seg.hdisplay - overlap) * links, m.hblank_start = (seg.hblank_start - overlap) * links;
  m.hblank_end = (seg.hblank_end - overlap) * links, m.hsync_start = (seg.hsync_start - overlap) * links;
  m.hsync_end = (seg.hsync_end - overlap) * links, m.htotal = (seg.htotal - overlap) * links;
  m.clock_khz = seg.clock_khz * links;
  *full = m;
  return true;
}

bool skl_mso_segment_timing(const ModeTiming& full, uint8_t links, uint8_t overlap, ModeTiming* seg) {
  if (links < 2) [[unlikely]] return false;
  const uint32_t fields[] = {full.hdisplay, full.hblank_start, full.hblank_end, full.hsync_start, full.hsync_end, full.htotal, full.clock_khz};
  for (const uint32_t f : fields) {
    if (f % links != 0) [[unlikely]] return false;
  }
  ModeTiming m = full;
  m.hdisplay = full.hdisplay / links + overlap, m.hblank_start = full.hblank_start / links + overlap;
  m.hblank_end = full.hblank_end / links + overlap, m.hsync_start = full.hsync_start / links + overlap;
  m.hsync_end = full.hsync_end / links + overlap, m.htotal = full.htotal / links + overlap;
  m.clock_khz = full.clock_khz / links;
  *seg = m;
  return true;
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
