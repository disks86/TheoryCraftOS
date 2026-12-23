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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoModeset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoScdc.hpp"

namespace hardware::nv_evo {

namespace {

constexpr uint32_t kEdidBlock = 128;
constexpr uint32_t kDtdBytes = 18;
constexpr uint8_t kCtaTag = 0x02;

// One 18-byte detailed timing descriptor (EDID 1.3/1.4 section 3.10.2). False for a monitor descriptor (clock 0) and for the timings the
// unit does not drive (interlaced, stereo).
bool decode_dtd(ConstByteView d, NvEvoMode& out) {
  const uint32_t clock_10khz = uint32_t{d[0]} | uint32_t{d[1]} << 8;
  if (clock_10khz == 0) return false;
  const uint8_t flags = d[17];
  if ((flags & 0x80u) != 0 || (flags & 0x60u) != 0) return false;   // interlaced; stereo (bits 6:5)
  const uint32_t h_active = d[2] | (uint32_t{d[4]} & 0xf0u) << 4;
  const uint32_t h_blank = d[3] | (uint32_t{d[4]} & 0x0fu) << 8;
  const uint32_t v_active = d[5] | (uint32_t{d[7]} & 0xf0u) << 4;
  const uint32_t v_blank = d[6] | (uint32_t{d[7]} & 0x0fu) << 8;
  const uint32_t h_sync_offset = d[8] | (uint32_t{d[11]} & 0xc0u) << 2;
  const uint32_t h_sync_width = d[9] | (uint32_t{d[11]} & 0x30u) << 4;
  const uint32_t v_sync_offset = (uint32_t{d[10]} >> 4) | (uint32_t{d[11]} & 0x0cu) << 2;
  const uint32_t v_sync_width = (uint32_t{d[10]} & 0x0fu) | (uint32_t{d[11]} & 0x03u) << 4;
  NvEvoMode m;
  m.clock_khz = clock_10khz * 10u;
  m.hdisplay = h_active;
  m.hsync_start = h_active + h_sync_offset;
  m.hsync_end = m.hsync_start + h_sync_width;
  m.htotal = h_active + h_blank;
  m.vdisplay = v_active;
  m.vsync_start = v_active + v_sync_offset;
  m.vsync_end = m.vsync_start + v_sync_width;
  m.vtotal = v_active + v_blank;
  m.hsync_negative = (flags & 0x02u) == 0;
  m.vsync_negative = (flags & 0x04u) == 0;
  NvEvoRaster raster;
  if (nv_evo_raster(m, raster) != NvEvoStatus::Ok) return false;   // a timing the head cannot take
  out = m;
  return true;
}

uint8_t ffs_index(uint32_t mask) { return mask == 0 ? 0 : static_cast<uint8_t>(__builtin_ctz(mask)); }

bool nvd(const NvEvoChip& chip) { return chip.family == NvEvoFamily::NvDisplay; }
bool nv50_plus(const NvEvoChip& chip) {
  return chip.family == NvEvoFamily::Evo1 || chip.family == NvEvoFamily::Evo2 || chip.family == NvEvoFamily::NvDisplay;
}

// The EVO depth code of an NVDisplay head depth code (12.3.6: 1 18 bpp, 4 24 bpp, 5 30 bpp); the inverse of nv_evo_nvd_depth.
uint8_t evo_depth_of_nvd(uint8_t code) {
  switch (code) {
    case 1: return 2;
    case 5: return 6;
    default: return 5;
  }
}
uint32_t bpc_of_depth(uint8_t code) {
  switch (code) {
    case 2: return 6;
    case 6: return 10;
    default: return 8;
  }
}

void keep_first(NvEvoStatus& first, NvEvoStatus s) {
  if (first == NvEvoStatus::Ok && s != NvEvoStatus::Ok) first = s;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Monitor timings

uint32_t nv_evo_mode_refresh_millihz(const NvEvoMode& m) {
  const uint64_t pixels = uint64_t{m.htotal} * m.vtotal;
  if (pixels == 0) return 0;
  return static_cast<uint32_t>((uint64_t{m.clock_khz} * 1'000'000u + pixels / 2u) / pixels);
}

bool nv_evo_same_timing(const NvEvoMode& a, const NvEvoMode& b) {
  return a.clock_khz == b.clock_khz && a.hdisplay == b.hdisplay && a.hsync_start == b.hsync_start && a.hsync_end == b.hsync_end &&
         a.htotal == b.htotal && a.vdisplay == b.vdisplay && a.vsync_start == b.vsync_start && a.vsync_end == b.vsync_end &&
         a.vtotal == b.vtotal && a.interlaced == b.interlaced && a.frame_packed == b.frame_packed && a.hsync_negative == b.hsync_negative &&
         a.vsync_negative == b.vsync_negative && (a.hblank_end == 0 ? a.htotal : a.hblank_end) == (b.hblank_end == 0 ? b.htotal : b.hblank_end) &&
         (a.vblank_end == 0 ? a.vtotal : a.vblank_end) == (b.vblank_end == 0 ? b.vtotal : b.vblank_end);
}

uint32_t nv_evo_edid_timings(ConstByteView edid, ArrayView<NvEvoTiming> out) {
  static constexpr uint8_t kHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  if (edid.size() < kEdidBlock || !edid.first(8).equals(ConstByteView(kHeader, 8))) [[unlikely]] return 0;
  uint32_t count = 0;
  const auto add = [&](ConstByteView d, bool first_of_base) {
    NvEvoMode m;
    if (!decode_dtd(d, m) || count >= out.size()) return;
    for (uint32_t i = 0; i < count; ++i) {
      if (nv_evo_same_timing(out[i].mode, m)) return;
    }
    out[count++] = NvEvoTiming{m, nv_evo_mode_refresh_millihz(m), first_of_base};
  };
  for (uint32_t k = 0; k < 4; ++k) add(edid.subview(0x36u + k * kDtdBytes, kDtdBytes), k == 0);
  // CTA-861 extensions: byte 2 is the offset of the first DTD (0: none, 4: no data blocks); DTDs run up to the checksum byte.
  const uint64_t blocks = edid.size() / kEdidBlock;
  for (uint64_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag) continue;
    const uint32_t offset = block[2];
    if (offset < 4) continue;
    for (uint32_t o = offset; o + kDtdBytes <= kEdidBlock - 1u; o += kDtdBytes) add(block.subview(o, kDtdBytes), false);
  }
  return count;
}

uint32_t nv_evo_eld_from_edid(ConstByteView edid, bool dp, ByteView out) {
  static constexpr uint8_t kHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  static constexpr uint32_t kName = 20, kMaxName = 16, kMaxSads = 15;
  if (out.size() < kNvEvoEldMaxBytes || edid.size() < kEdidBlock || !edid.first(8).equals(ConstByteView(kHeader, 8))) [[unlikely]] return 0;
  uint8_t sads[kMaxSads * 3] = {};
  uint32_t sad_count = 0;
  uint8_t speakers = 0, cea_revision = 0;
  bool audio = false;
  const uint64_t blocks = edid.size() / kEdidBlock;
  for (uint64_t b = 1; b < blocks; ++b) {
    const ConstByteView block = edid.subview(b * kEdidBlock, kEdidBlock);
    if (block[0] != kCtaTag) continue;
    if (cea_revision == 0) cea_revision = block[1];
    const uint32_t end = block[2] < 4 ? 4u : (block[2] > kEdidBlock - 1u ? kEdidBlock - 1u : uint32_t{block[2]});
    // The data block collection: a header byte (tag 7:5, length 4:0) and its payload, from byte 4 to the DTD offset.
    for (uint32_t o = 4; o < end;) {
      const uint32_t tag = block[o] >> 5, length = block[o] & 0x1fu;
      if (length > end - o - 1u) [[unlikely]] break;   // a block running past the collection: the rest is not trusted
      if (tag == 1) {   // audio: short audio descriptors of 3 bytes
        audio = true;
        for (uint32_t s = 0; s + 3 <= length && sad_count < kMaxSads; s += 3, ++sad_count) {
          for (uint32_t k = 0; k < 3; ++k) sads[sad_count * 3 + k] = block[o + 1 + s + k];
        }
      } else if (tag == 4 && length >= 1) {   // speaker allocation
        speakers = block[o + 1];
      }
      o += 1 + length;
    }
  }
  if (!audio) return 0;
  // The display name descriptor (tag 0xfc) of block 0: up to 13 characters ended by 0x0a.
  char name[kMaxName] = {};
  uint32_t name_length = 0;
  for (uint32_t k = 0; k < 4; ++k) {
    const ConstByteView d = edid.subview(0x36u + k * kDtdBytes, kDtdBytes);
    if (d[0] != 0 || d[1] != 0 || d[3] != 0xfc) continue;
    for (uint32_t i = 5; i < kDtdBytes && d[i] != 0x0a && name_length < kMaxName; ++i) name[name_length++] = static_cast<char>(d[i]);
    break;
  }
  ByteView eld = out.first(kNvEvoEldMaxBytes);
  eld.fill(0);
  eld[0] = 2u << 3;   // ELD version 2 (CEA-861-D)
  eld[4] = static_cast<uint8_t>((cea_revision & 7u) << 5 | name_length);
  eld[5] = static_cast<uint8_t>(sad_count << 4 | (dp ? 1u : 0u) << 2);
  eld[7] = speakers;
  eld[16] = edid[8], eld[17] = edid[9];     // manufacturer
  eld[18] = edid[10], eld[19] = edid[11];   // product code
  for (uint32_t i = 0; i < name_length; ++i) eld[kName + i] = static_cast<uint8_t>(name[i]);
  for (uint32_t i = 0; i < sad_count * 3; ++i) eld[kName + name_length + i] = sads[i];
  const uint32_t baseline = kName - 4u + name_length + sad_count * 3u;
  const uint32_t words = (baseline + 3u) / 4u;
  eld[2] = static_cast<uint8_t>(words);
  return 4u + words * 4u;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Routes and core methods

NvEvoStatus nv_evo_route_from_boot(const NvEvoChip& chip, const NvEvoBootHead& boot, NvEvoOutputRoute& out) {
  out = NvEvoOutputRoute{};
  if (!boot.output.found) [[unlikely]] return NvEvoStatus::BadArgument;
  out.type = boot.output.type;
  out.index = boot.output.index;
  out.protocol = boot.output.state.protocol;
  out.link = boot.output.type == NvEvoOrType::Sor ? boot.output.state.link_mask : 0;
  // EVO1 keeps the depth in the OR state, EVO2 and NVDisplay in the head state (12.3.6).
  if (chip.family == NvEvoFamily::Evo1) out.depth = boot.output.state.depth;
  else if (nvd(chip)) out.depth = evo_depth_of_nvd(boot.state.depth);
  else out.depth = boot.state.depth;
  out.bpc = bpc_of_depth(out.depth);
  out.dp = boot.dp_link;
  out.panel = boot.output.has_output && (boot.output.output.type == dcb_type::kLvds || boot.output.output.edp);
  out.valid = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_attach_methods(const NvEvoChip& chip, uint32_t head, const NvEvoOutputRoute& route, const NvEvoMode& mode, NvEvoMethodList& out) {
  if (!route.valid || head >= kNvEvoMaxBootHeads) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoRaster raster;
  if (const NvEvoStatus s = nv_evo_raster(mode, raster); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (route.double_clock) {   // 12.14.4 step 2: the head runs at twice the pixel clock
    if (raster.clock_khz > 0x7fffffffu) [[unlikely]] return NvEvoStatus::BadArgument;
    raster.clock_khz *= 2u;
    raster.clock_hz = 0;
  }
  NvEvoOrControl control;
  control.type = route.type;
  control.index = route.index;
  control.head_mask = 1u << head;
  control.protocol = route.protocol;
  control.hsync_negative = mode.hsync_negative;
  control.vsync_negative = mode.vsync_negative;
  control.pixel_depth = route.depth;
  if (const NvEvoStatus s = nv_evo_or_control(chip, control, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = nv_evo_head_mode(chip, head, raster, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip.head_layout != NvEvoHeadLayout::L507d && chip.head_layout != NvEvoHeadLayout::L827d) {
    NvEvoHeadOutput o;
    o.hsync_negative = mode.hsync_negative;
    o.vsync_negative = mode.vsync_negative;
    o.depth = route.depth;
    o.interlaced = mode.interlaced;
    if (const NvEvoStatus s = nv_evo_head_output_resource(chip, head, o, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  // A 24-bit picture: dithered down for an output below 8 bpc (12.2.4 "auto").
  if (const NvEvoStatus s = nv_evo_head_dither(chip, head, nv_evo_dither_auto(24, route.bpc), out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoSaturation neutral;
  if (const NvEvoStatus s = nv_evo_saturation(100, 90, neutral); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return nv_evo_head_procamp(chip, head, neutral, out);
}

NvEvoStatus nv_evo_detach_methods(const NvEvoChip& chip, uint32_t head, const NvEvoOutputRoute& route, NvEvoMethodList& out) {
  if (!route.valid || head >= kNvEvoMaxBootHeads) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!nvd(chip)) {
    NvEvoCoreSurface off;   // enable false: CONTEXT_DMA_ISO 0
    if (const NvEvoStatus s = nv_evo_head_core_surface(chip, head, off, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  NvEvoOrControl control;
  control.type = route.type;
  control.index = route.index;
  control.head_mask = 0;
  control.protocol = route.protocol;
  return nv_evo_or_control(chip, control, out);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Links of the host

bool NvEvoCcbLinks::port(const NvEvoDcbOutput& output, NvEvoI2cPort& out) const {
  if (output.i2c_index == 0xf) return false;
  NvEvoCcbEntry ccb;
  if (!bios_.ccb_entry(output.i2c_index, ccb)) return false;
  return nv_evo_i2c_port(chip_, false, ccb, out) == NvEvoStatus::Ok;
}

IDpcdAux* NvEvoCcbLinks::dpcd(uint32_t, const NvEvoDcbOutput& output) {
  NvEvoI2cPort p;
  if (!port(output, p) || p.aux == NvEvoI2cPort::kNone) return nullptr;
  return &aux_.emplace(bar0_, time_, chip_, p.aux, p.shared);
}

II2cBus* NvEvoCcbLinks::ddc(uint32_t, const NvEvoDcbOutput& output) {
  NvEvoI2cPort p;
  if (!port(output, p) || p.pins == NvEvoI2cPins::None) return nullptr;
  NvEvoI2cBus& bus = bus_.emplace(bar0_, time_, chip_, p);
  if (bus.init() != NvEvoStatus::Ok) [[unlikely]] {
    bus_.reset();
    return nullptr;
  }
  return &bus;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The host's engine

NvEvoOutputEngine::NvEvoOutputEngine(const NvEvoChip& chip, const NvEvoOutputEngineParts& parts) : chip_(chip), parts_(parts) {}

NvEvoPanelPower* NvEvoOutputEngine::panel(uint32_t head) {
  if (parts_.gpio == nullptr || head >= kNvEvoMaxBootHeads) return nullptr;
  if (!panels_[head]) panels_[head].emplace(*parts_.gpio, *parts_.bios, *parts_.time);
  return panels_[head].get();
}

NvEvoDpOutputKey NvEvoOutputEngine::dp_key(const NvEvoOutputConfig& c, const NvEvoOutputRoute& r) const {
  NvEvoDpOutputKey k;
  k.dcb_index = c.dcb_index;
  k.hasht = c.output.hasht();
  // 12.3.4: 0x100 << head | ffs(link) << 6 | or (the DCB entry's OR field, as the supervisor's scripts take it).
  const uint8_t link = r.link == 0 ? 1u : r.link;
  k.hashm = static_cast<uint16_t>(0x100u << c.head | static_cast<uint32_t>(__builtin_ffs(link)) << 6 | (c.output.or_mask & 0xfu));
  k.or_index = static_cast<uint8_t>(r.index);
  k.link = link;
  return k;
}

NvEvoStatus NvEvoOutputEngine::choose_or(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  const NvEvoDcbOutput& o = c.output;
  if (o.or_mask == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t own = ffs_index(o.or_mask);
  if (o.type == dcb_type::kCrt) {
    if (nvd(chip_)) [[unlikely]] return NvEvoStatus::Unsupported;   // no DACs on NVDisplay
    if (!(parts_.resources.dac_mask >> own & 1u)) [[unlikely]] return NvEvoStatus::BadArgument;
    r.type = NvEvoOrType::Dac;
    r.index = own;
    return NvEvoStatus::Ok;
  }
  if (o.location != 0) {
    // External encoders (12.4.3, 12.14.4): TMDS through a PIOR on EVO1. External DP needs the encoder's own training (NvEvoAnx9805).
    if (o.type != dcb_type::kTmds) [[unlikely]] return NvEvoStatus::Unsupported;
    if (chip_.family != NvEvoFamily::Evo1) [[unlikely]] return NvEvoStatus::Unsupported;
    if (!(parts_.resources.pior_mask >> own & 1u) || c.head > 1) [[unlikely]] return NvEvoStatus::BadArgument;
    r.type = NvEvoOrType::Pior;
    r.index = own;
    return NvEvoStatus::Ok;
  }
  r.type = NvEvoOrType::Sor;
  if (chip_.display < NvEvoDisplayImpl::Gm200) {
    if (!(parts_.resources.sor_mask >> own & 1u)) [[unlikely]] return NvEvoStatus::BadArgument;
    if (c.sors_in_use >> own & 1u) [[unlikely]] return NvEvoStatus::NoSpace;
    r.index = own;
    return NvEvoStatus::Ok;
  }
  // GM200+ (12.4.3): the pad is the DCB's; the routing policy picks the SOR.
  bool routed = false;
  uint32_t armed = 0;
  uint8_t links = 0;
  if (const NvEvoStatus s = parts_.outputs->route_get(own, o.link, routed, armed, links); s != NvEvoStatus::Ok) [[unlikely]] return s;
  NvEvoSorChoiceRequest q;
  q.identity = o.type == dcb_type::kLvds || o.edp;
  q.identity_sor = own;
  q.armed_sor = routed ? static_cast<int32_t>(armed) : -1;
  q.free_mask = parts_.resources.sor_mask & ~c.sors_in_use;
  q.audio = c.audio;
  if (chip_.has_hda) {
    const uint32_t sors = parts_.resources.sor_mask == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(parts_.resources.sor_mask));
    if (const NvEvoStatus s = parts_.outputs->hda_sors(sors, q.hda_mask); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  uint32_t sor = 0;
  if (const NvEvoStatus s = nv_evo_choose_sor(q, sor); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (q.identity && (c.sors_in_use >> sor & 1u)) [[unlikely]] return NvEvoStatus::NoSpace;
  r.index = sor;
  if (!routed || armed != sor) {
    if (const NvEvoStatus s = parts_.outputs->route(own, o.link, static_cast<int32_t>(sor), 0); s != NvEvoStatus::Ok) [[unlikely]] return s;
    r.routed = true;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputEngine::attach_link(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  const NvEvoDcbOutput& o = c.output;
  const uint32_t bpc = c.sink_max_bpc == 0 ? 8u : c.sink_max_bpc;
  if (o.type == dcb_type::kDp) {
    if (!chip_.has_dp) [[unlikely]] return NvEvoStatus::Unsupported;
    IDpcdAux* aux = parts_.links->dpcd(c.dcb_index, o);
    if (aux == nullptr) [[unlikely]] return NvEvoStatus::NotFound;
    NvEvoDpSor sor(*parts_.bar0, *parts_.time, chip_);
    NvEvoDpTrainer trainer(sor, *aux, *parts_.bios, *parts_.time);
    r.link = o.link == 0 ? 1u : o.link;
    NvEvoDpEnableRequest q;
    q.key = dp_key(c, r);
    q.dcb_max_bw = o.dp_max_bw;
    q.dcb_max_lanes = o.dp_max_lanes;
    q.edp = o.edp;
    q.pixel_khz = c.mode.clock_khz;
    q.sink_max_bpc = bpc;
    NvEvoDpEnableResult result;
    if (const NvEvoStatus s = trainer.enable(q, o.edp ? panel(c.head) : nullptr, result); s != NvEvoStatus::Ok) [[unlikely]] return s;
    r.protocol = result.protocol;
    r.depth = result.depth;
    r.bpc = result.bpc;
    r.dp = NvEvoDpLinkConfig{static_cast<uint8_t>(result.lanes), static_cast<uint8_t>(result.bw), result.caps.enhanced_framing()};
    // Stage 2.2 of the supervisor this commit starts computes the transfer unit from the link (12.7.6).
    if (const NvEvoStatus s = parts_.stage->set_dp_link(c.dcb_index, r.dp); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (chip_.family != NvEvoFamily::Evo1) {
      // GF119+: the client's SST watermark and blanking symbols (12.7.7).
      NvEvoDpSstInput in;
      in.pixel_hz = uint64_t{c.mode.clock_khz} * 1000u;
      in.bw = result.bw;
      in.lanes = result.lanes;
      in.depth_bits = result.bpc * 3u;
      in.enhanced_framing = r.dp.enhanced_framing;
      in.h_active = c.mode.hdisplay;
      in.h_total = c.mode.htotal;
      NvEvoDpSst sst;
      if (const NvEvoStatus s = nv_evo_dp_sst(in, sst); s != NvEvoStatus::Ok) [[unlikely]] return s;
      if (const NvEvoStatus s = sor.sst(c.head, sst); s != NvEvoStatus::Ok) [[unlikely]] return s;
    }
    return NvEvoStatus::Ok;
  }
  NvEvoProtocolRequest q;
  q.output = o;
  q.pixel_clock_khz = c.mode.clock_khz;
  q.hdmi_sink = c.hdmi_sink;
  if (o.type == dcb_type::kLvds) {
    if (parts_.bios->lvds_panel(q.panel)) q.panel_strap_dual = q.panel.dual_link;
  }
  NvEvoProtocolChoice choice;
  if (const NvEvoStatus s = nv_evo_choose_protocol(q, choice); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (choice.type != r.type) [[unlikely]] return NvEvoStatus::BadArgument;   // the DCB entry and its OR disagree
  r.protocol = choice.protocol;
  r.link = choice.link;
  r.depth = choice.depth;
  r.double_clock = choice.double_clock;
  r.bpc = o.type == dcb_type::kLvds ? (choice.depth == 2 ? 6u : 8u) : 8u;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputEngine::prepare(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  r = NvEvoOutputRoute{};
  if (parts_.bar0 == nullptr || parts_.time == nullptr || parts_.bios == nullptr || parts_.outputs == nullptr || parts_.stage == nullptr ||
      parts_.links == nullptr) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  if (!nv50_plus(chip_)) [[unlikely]] return NvEvoStatus::Unsupported;   // NV04: NvEvoNv04Display
  if (chip_.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::GspOwned;
  if (c.head >= kNvEvoMaxBootHeads || !(parts_.resources.head_mask >> c.head & 1u) || !(c.output.heads >> c.head & 1u)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  if (c.output.type != dcb_type::kCrt && c.output.type != dcb_type::kTmds && c.output.type != dcb_type::kLvds && c.output.type != dcb_type::kDp)
      [[unlikely]] {
    return NvEvoStatus::BadArgument;   // TV and SDI have no OR protocol on chip (12.4.2)
  }
  if (const NvEvoStatus s = choose_or(c, r); s != NvEvoStatus::Ok) [[unlikely]] {
    if (r.routed) (void)parts_.outputs->route(ffs_index(c.output.or_mask), c.output.link, -1, 0);
    r = NvEvoOutputRoute{};
    return s;
  }
  r.valid = true;
  r.panel = c.output.type == dcb_type::kLvds || c.output.edp;
  // From here a failure undoes everything through release().
  NvEvoStatus status = NvEvoStatus::Ok;
  switch (r.type) {
    case NvEvoOrType::Dac: status = parts_.outputs->dac_power(r.index, false, dac_power::kOn); break;
    case NvEvoOrType::Sor: status = parts_.outputs->sor_power(r.index, true); break;
    case NvEvoOrType::Pior: status = parts_.outputs->pior_power(r.index, true); break;
  }
  if (status == NvEvoStatus::Ok && c.output.type == dcb_type::kLvds) {
    if (NvEvoPanelPower* p = panel(c.head)) {
      status = p->on();
      if (status == NvEvoStatus::NotFound) status = NvEvoStatus::Ok;   // no PANEL_POWER line: the VBIOS scripts sequence the panel
    }
  }
  if (status == NvEvoStatus::Ok) status = attach_link(c, r);
  // HDMI is enabled before the protocol is attached (12.4.2), with HDMI 2.0 scrambling from GM200 (12.8.2).
  if (status == NvEvoStatus::Ok && c.hdmi_sink && r.type == NvEvoOrType::Sor && nv_evo_protocol_tmds(r.protocol) && chip_.has_hdmi) {
    uint8_t avi[Hdmi::kAviBytes] = {};
    HdmiMode hm;
    hm.clock_khz = c.mode.clock_khz;
    hm.hdisplay = c.mode.hdisplay;
    hm.vdisplay = c.mode.vdisplay;
    hm.htotal = c.mode.htotal;
    hm.vtotal = c.mode.vtotal;
    Hdmi::avi_infoframe(hm, ByteView(avi, sizeof(avi)));
    NvEvoHdmi hdmi(*parts_.bar0, *parts_.time, chip_);
    NvEvoHdmiSetup setup;
    setup.head = c.head;
    setup.sor = r.index;
    setup.h_total = c.mode.htotal;
    setup.h_display = c.mode.hdisplay;
    setup.avi = ConstByteView(avi, sizeof(avi));
    status = hdmi.enable(setup);
    if (status == NvEvoStatus::Ok) {
      r.hdmi = true;
      if (hdmi.scrambling_check(r.index) == NvEvoStatus::Ok) {
        II2cBus* ddc = parts_.links->ddc(c.dcb_index, c.output);
        Optional<NvEvoScdc> scdc;
        if (ddc != nullptr) scdc.emplace(*ddc);
        status = nv_evo_hdmi_scrambling(hdmi, scdc.get(), r.index, c.mode.clock_khz, false);
      }
    }
  }
  if (status != NvEvoStatus::Ok) [[unlikely]] {
    (void)release(c, r);
    return status;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputEngine::finish(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  if (!r.valid) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoStatus first = NvEvoStatus::Ok;
  // Audio (12.9, 12.4.2): TMDS to an HDMI sink and DP, on a SOR that can carry it.
  const bool carries_audio = r.type == NvEvoOrType::Sor && (nv_evo_protocol_dp(r.protocol) || (r.hdmi && nv_evo_protocol_tmds(r.protocol)));
  if (c.audio && carries_audio && chip_.has_hda) {
    const uint32_t sors = parts_.resources.sor_mask == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(parts_.resources.sor_mask));
    uint32_t hda = 0;
    keep_first(first, parts_.outputs->hda_sors(sors, hda));
    if (hda >> r.index & 1u) {
      if (nv_evo_protocol_dp(r.protocol)) {
        NvEvoDpSor sor(*parts_.bar0, *parts_.time, chip_);
        keep_first(first, sor.audio(r.index, c.head, true));
      }
      const ConstByteView eld = c.eld.size() > 0x60u ? c.eld.first(0x60u) : c.eld;
      const NvEvoStatus s = parts_.outputs->hda_plug(r.index, c.head, eld);
      keep_first(first, s);
      r.audio = s == NvEvoStatus::Ok;
    }
  }
  // A panel's backlight (12.12): back to the level it had before it was turned off, else full. A board without a PWM period (Unsupported)
  // leaves the backlight to the VBIOS scripts.
  if (r.panel && r.type == NvEvoOrType::Sor) {
    NvEvoBacklight backlight(*parts_.bar0, chip_, r.index);
    bool present = false;
    if (backlight.probe(present) == NvEvoStatus::Ok && present) {
      const uint32_t level = backlight_[c.head] != 0 ? backlight_[c.head] : backlight.max_level();
      const NvEvoStatus s = backlight.set(level);
      if (s != NvEvoStatus::Unsupported) keep_first(first, s);
    }
  }
  return first;
}

NvEvoStatus NvEvoOutputEngine::release(const NvEvoOutputConfig& c, NvEvoOutputRoute& r) {
  if (!r.valid || parts_.bar0 == nullptr || parts_.outputs == nullptr || parts_.time == nullptr || parts_.bios == nullptr) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  NvEvoStatus first = NvEvoStatus::Ok;
  NvEvoDpSor sor(*parts_.bar0, *parts_.time, chip_);
  if (r.audio) {
    if (nv_evo_protocol_dp(r.protocol)) keep_first(first, sor.audio(r.index, c.head, false));
    keep_first(first, parts_.outputs->hda_unplug(r.index, c.head));
    r.audio = false;
  }
  if (r.hdmi) {
    NvEvoHdmi hdmi(*parts_.bar0, *parts_.time, chip_);
    keep_first(first, hdmi.disable(c.head, r.index));
    r.hdmi = false;
  }
  // The backlight goes dark first (12.12), its level kept for the next finish().
  if (r.panel && r.type == NvEvoOrType::Sor && c.head < kNvEvoMaxBootHeads) {
    NvEvoBacklight backlight(*parts_.bar0, chip_, r.index);
    bool present = false;
    uint32_t level = 0;
    if (backlight.probe(present) == NvEvoStatus::Ok && present && backlight.get(level) == NvEvoStatus::Ok) {
      if (level != 0) backlight_[c.head] = level;
      const NvEvoStatus s = backlight.set(0);
      if (s != NvEvoStatus::Unsupported) keep_first(first, s);
    }
  }
  // The DP link off (script 4), the OR powered down, the panel supply off (15 "DPMS", NvEvoDpms).
  Optional<NvEvoDpTrainer> trainer;
  NvEvoDpmsOutput d;
  d.type = r.type;
  d.index = r.index;
  if (r.dp.lanes != 0) {
    if (IDpcdAux* aux = parts_.links != nullptr ? parts_.links->dpcd(c.dcb_index, c.output) : nullptr) {
      d.dp = &trainer.emplace(sor, *aux, *parts_.bios, *parts_.time);
      d.dp_key = dp_key(c, r);
    }
    if (parts_.stage != nullptr) keep_first(first, parts_.stage->set_dp_link(c.dcb_index, NvEvoDpLinkConfig{}));
  }
  d.panel = r.panel && c.head < kNvEvoMaxBootHeads ? panels_[c.head].get() : nullptr;
  NvEvoDpms dpms(*parts_.outputs);
  keep_first(first, dpms.off(d));
  if (r.routed) {
    keep_first(first, parts_.outputs->route(ffs_index(c.output.or_mask), c.output.link, -1, 0));
    r.routed = false;
  }
  r.valid = false;
  return first;
}

void NvEvoOutputEngine::service() {
  if (parts_.irq != nullptr) parts_.irq->poll();
}

}  // namespace hardware::nv_evo
