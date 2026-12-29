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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Display.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_nv30 {

namespace vb = nv_vbios;
namespace ev = nv_evo;
namespace nv04 = nv_evo::nv04;

namespace {

Nv30Status from_evo(ev::NvEvoStatus status) {
  switch (status) {
    case ev::NvEvoStatus::Ok: return Nv30Status::Ok;
    case ev::NvEvoStatus::Timeout: return Nv30Status::Timeout;
    case ev::NvEvoStatus::BadArgument: return Nv30Status::BadArgument;
    case ev::NvEvoStatus::DeviceLost: return Nv30Status::NoDevice;
    case ev::NvEvoStatus::NoDevice: return Nv30Status::NoDevice;
    default: return Nv30Status::Unsupported;
  }
}

// Writes "<stem>-<n>" into `out` (16 bytes, n below 100).
void connector_name(const char* stem, uint32_t n, char (&out)[16]) {
  uint32_t i = 0;
  for (; stem[i] != '\0' && i < 12; ++i) out[i] = stem[i];
  out[i++] = '-';
  if (n >= 10) out[i++] = static_cast<char>('0' + (n / 10) % 10);
  out[i++] = static_cast<char>('0' + n % 10);
  out[i] = '\0';
}

const char* connector_stem(ConnectorType type) {
  switch (type) {
    case ConnectorType::Vga: return "VGA";
    case ConnectorType::Dvi: return "DVI";
    case ConnectorType::Hdmi: return "HDMI";
    case ConnectorType::Internal: return "LVDS";
    case ConnectorType::Composite: return "TV";
    case ConnectorType::Component: return "TV";
    default: return "Unknown";
  }
}

bool edid_block_ok(ConstByteView block) {
  if (block.size() < i2c_edid::kBlockBytes) [[unlikely]] return false;
  uint32_t sum = 0;
  for (uint32_t i = 0; i < i2c_edid::kBlockBytes; ++i) sum += block[i];
  return (sum & 0xffu) == 0;
}

bool same_timing(const ev::NvEvoNv04Mode& a, const ev::NvEvoNv04Mode& b) {
  return a.clock_khz == b.clock_khz && a.hdisplay == b.hdisplay && a.hsync_start == b.hsync_start && a.hsync_end == b.hsync_end &&
         a.htotal == b.htotal && a.vdisplay == b.vdisplay && a.vsync_start == b.vsync_start && a.vsync_end == b.vsync_end &&
         a.vtotal == b.vtotal && a.interlaced == b.interlaced;
}

// Appends `mode` unless an equal timing is there. False when `out` is full.
bool add_mode(ArrayView<Nv30Mode> out, uint32_t& count, const Nv30Mode& mode) {
  for (uint32_t i = 0; i < count; ++i) {
    if (same_timing(out[i].timing, mode.timing)) return true;
  }
  if (count >= out.size()) return false;
  out[count++] = mode;
  return true;
}

constexpr uint32_t kNoOutput = 0xffffffffu;

}  // namespace

// ---- Outputs and connectors ----

bool nv30_output_kind(uint8_t dcb_type, Nv30OutputKind* out) {
  switch (dcb_type) {
    case vb::kDcbOutputAnalog: *out = Nv30OutputKind::Analog; return true;
    case vb::kDcbOutputTv: *out = Nv30OutputKind::Tv; return true;
    case vb::kDcbOutputTmds: *out = Nv30OutputKind::Tmds; return true;
    case vb::kDcbOutputLvds: *out = Nv30OutputKind::Lvds; return true;
    default: return false;
  }
}

Nv30Status Nv30OutputList::build(ArrayView<const vb::NvVbiosDcbOutput> dcb) {
  output_count_ = connector_count_ = skipped_ = 0;
  for (const vb::NvVbiosDcbOutput& entry : dcb) {
    Nv30OutputKind kind;
    if (!nv30_output_kind(entry.type, &kind)) {
      ++skipped_;
      continue;
    }
    if (output_count_ >= kMaxOutputs) [[unlikely]] return Nv30Status::BadArgument;
    uint32_t slot = connector_count_;
    for (uint32_t c = 0; c < connector_count_; ++c) {
      if (connectors_[c].dcb_connector == entry.connector) {
        slot = c;
        break;
      }
    }
    if (slot == connector_count_) {
      if (connector_count_ >= kMaxConnectors) [[unlikely]] return Nv30Status::BadArgument;
      connectors_[slot] = Nv30Connector{};
      connectors_[slot].dcb_connector = entry.connector;
      ++connector_count_;
    }
    Nv30Connector& c = connectors_[slot];
    if (c.output_count >= Nv30Connector::kMaxOutputs) [[unlikely]] return Nv30Status::BadArgument;
    Nv30Output& o = outputs_[output_count_];
    o.dcb = entry;
    o.kind = kind;
    o.connector = static_cast<uint8_t>(slot);
    c.outputs[c.output_count++] = static_cast<uint8_t>(output_count_);
    // A TV entry's I2C index names its encoder's bus, not a DDC line.
    if (c.ddc == Nv30Connector::kNoDdc && kind != Nv30OutputKind::Tv && entry.i2c_index != vb::kDcbI2cNone) c.ddc = entry.i2c_index;
    ++output_count_;
  }
  uint32_t numbers[16] = {};
  for (uint32_t i = 0; i < connector_count_; ++i) {
    Nv30Connector& c = connectors_[i];
    bool crt = false, tmds = false, hdmi = false, lvds = false, tv = false, component = false;
    for (uint32_t k = 0; k < c.output_count; ++k) {
      const Nv30Output& o = outputs_[c.outputs[k]];
      crt |= o.kind == Nv30OutputKind::Analog;
      tmds |= o.kind == Nv30OutputKind::Tmds;
      hdmi |= o.kind == Nv30OutputKind::Tmds && o.dcb.dfp_hdmi_allowed;
      lvds |= o.kind == Nv30OutputKind::Lvds;
      tv |= o.kind == Nv30OutputKind::Tv;
      component |= o.kind == Nv30OutputKind::Tv && o.dcb.tv_component;
    }
    c.type = lvds ? ConnectorType::Internal
             : tmds ? (hdmi && !crt ? ConnectorType::Hdmi : ConnectorType::Dvi)
             : crt  ? ConnectorType::Vga
             : tv   ? (component ? ConnectorType::Component : ConnectorType::Composite)
                    : ConnectorType::Unknown;
    const uint32_t t = static_cast<uint32_t>(c.type) & 15u;
    connector_name(connector_stem(c.type), ++numbers[t], c.name);
  }
  return Nv30Status::Ok;
}

// ---- EDID ----

bool Nv30DdcI2c::transfer(ArrayView<Message> messages) {
  if (messages.size() == 1 && !messages[0].read) return bus_.write(messages[0].address, messages[0].data) == vb::NvVbiosI2cStatus::Ok;
  if (messages.size() == 2 && !messages[0].read && messages[1].read && messages[0].address == messages[1].address) {
    return bus_.write_read(messages[0].address, messages[0].data, messages[1].data) == vb::NvVbiosI2cStatus::Ok;
  }
  // A read without an offset write, or a combined transfer to two addresses (the E-DDC segment pointer): see INv30DdcBus.
  return false;
}

uint32_t nv30_refresh_millihz(const ev::NvEvoNv04Mode& t) {
  const uint64_t pixels = uint64_t{t.htotal} * t.vtotal;
  if (pixels == 0) [[unlikely]] return 0;
  // Interlaced: the field rate (two fields per frame of vtotal lines).
  const uint64_t rate = uint64_t{t.clock_khz} * 1000000ull * (t.interlaced ? 2u : 1u) / pixels;
  return rate > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(rate);
}

bool nv30_edid_detailed_timing(ConstByteView d, Nv30Mode* out) {
  if (d.size() < 18) [[unlikely]] return false;
  const uint32_t clock = (uint32_t{d[0]} | uint32_t{d[1]} << 8) * 10u;
  if (clock == 0) return false;   // a display descriptor
  const uint32_t hactive = d[2] | uint32_t{d[4] & 0xf0u} << 4;
  const uint32_t hblank = d[3] | uint32_t{d[4] & 0x0fu} << 8;
  const uint32_t vactive = d[5] | uint32_t{d[7] & 0xf0u} << 4;
  const uint32_t vblank = d[6] | uint32_t{d[7] & 0x0fu} << 8;
  const uint32_t hso = d[8] | uint32_t{d[11] & 0xc0u} << 2;
  const uint32_t hspw = d[9] | uint32_t{d[11] & 0x30u} << 4;
  const uint32_t vso = (d[10] >> 4) | uint32_t{d[11] & 0x0cu} << 2;
  const uint32_t vspw = (d[10] & 0x0fu) | uint32_t{d[11] & 0x03u} << 4;
  const uint8_t flags = d[17];
  if (hactive == 0 || vactive == 0 || hspw == 0 || vspw == 0) [[unlikely]] return false;
  if (hso + hspw > hblank || vso + vspw > vblank) [[unlikely]] return false;
  Nv30Mode m;
  m.timing.clock_khz = clock;
  m.timing.hdisplay = static_cast<uint16_t>(hactive);
  m.timing.hsync_start = static_cast<uint16_t>(hactive + hso);
  m.timing.hsync_end = static_cast<uint16_t>(hactive + hso + hspw);
  m.timing.htotal = static_cast<uint16_t>(hactive + hblank);
  m.timing.interlaced = (flags & 0x80u) != 0;
  const uint32_t scale = m.timing.interlaced ? 2u : 1u;
  m.timing.vdisplay = static_cast<uint16_t>(vactive * scale);
  m.timing.vsync_start = static_cast<uint16_t>((vactive + vso) * scale);
  m.timing.vsync_end = static_cast<uint16_t>((vactive + vso + vspw) * scale);
  m.timing.vtotal = static_cast<uint16_t>((vactive + vblank) * scale + (m.timing.interlaced ? 1u : 0u));
  // Bits 4:3 = 3: digital separate sync, bit 2 vsync positive, bit 1 hsync positive. Other kinds give no polarity.
  if (((flags >> 3) & 3u) == 3u) {
    m.timing.polarity_given = true;
    m.timing.vsync_negative = (flags & 0x04u) == 0;
    m.timing.hsync_negative = (flags & 0x02u) == 0;
  }
  m.refresh_millihz = nv30_refresh_millihz(m.timing);
  *out = m;
  return true;
}

uint32_t nv30_edid_modes(ConstByteView edid, ArrayView<Nv30Mode> out) {
  static constexpr uint8_t kHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  uint32_t count = 0;
  if (edid.size() < i2c_edid::kBlockBytes || !edid_block_ok(edid.first(i2c_edid::kBlockBytes))) [[unlikely]] return 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (edid[i] != kHeader[i]) [[unlikely]] return 0;
  }
  // The first descriptor is the preferred timing when feature bit 1 says so (always set from EDID 1.3 on, implied by 1.4).
  const bool first_preferred = (edid[24] & 0x02u) != 0 || (edid[18] == 1 && edid[19] >= 4);
  for (uint32_t k = 0; k < 4; ++k) {
    Nv30Mode m;
    if (!nv30_edid_detailed_timing(edid.subview(54 + k * 18, 18), &m)) continue;
    m.preferred = k == 0 && first_preferred;
    if (!add_mode(out, count, m)) return count;
  }
  const uint32_t extensions = edid[126];
  for (uint32_t b = 1; b <= extensions; ++b) {
    const uint64_t start = uint64_t{b} * i2c_edid::kBlockBytes;
    if (start + i2c_edid::kBlockBytes > edid.size()) break;   // the reader left the block out
    const ConstByteView block = edid.subview(start, i2c_edid::kBlockBytes);
    if (!edid_block_ok(block) || block[0] != 0x02) continue;   // CTA-861 extensions only
    const uint32_t dtd = block[2];
    if (dtd < 4 || dtd > 127) continue;   // 0: no data and no descriptors
    for (uint32_t off = dtd; off + 18 <= 127; off += 18) {
      Nv30Mode m;
      if (!nv30_edid_detailed_timing(block.subview(off, 18), &m)) break;   // a zero clock ends the descriptors
      if (!add_mode(out, count, m)) return count;
    }
  }
  return count;
}

uint32_t nv30_fallback_modes(ArrayView<Nv30Mode> out) {
  // VESA DMT: 640x480@60 (25.175 MHz, -h -v), 800x600@60 (40 MHz, +h +v), 1024x768@60 (65 MHz, -h -v).
  struct Dmt {
    uint32_t clock;
    uint16_t h[4], v[4];
    bool negative;
  };
  static constexpr Dmt kModes[] = {
      {25175, {640, 656, 752, 800}, {480, 490, 492, 525}, true},
      {40000, {800, 840, 968, 1056}, {600, 601, 605, 628}, false},
      {65000, {1024, 1048, 1184, 1344}, {768, 771, 777, 806}, true},
  };
  uint32_t count = 0;
  for (const Dmt& d : kModes) {
    if (count >= out.size()) break;
    Nv30Mode m;
    m.timing.clock_khz = d.clock;
    m.timing.hdisplay = d.h[0];
    m.timing.hsync_start = d.h[1];
    m.timing.hsync_end = d.h[2];
    m.timing.htotal = d.h[3];
    m.timing.vdisplay = d.v[0];
    m.timing.vsync_start = d.v[1];
    m.timing.vsync_end = d.v[2];
    m.timing.vtotal = d.v[3];
    m.timing.polarity_given = true;
    m.timing.hsync_negative = d.negative;
    m.timing.vsync_negative = d.negative;
    m.refresh_millihz = nv30_refresh_millihz(m.timing);
    out[count++] = m;
  }
  return count;
}

// ---- FIFO, routing, flat-panel values ----

ev::NvEvoNv04Arb nv30_fifo_values(uint16_t pci_device) {
  ev::NvEvoNv04Arb a;
  const uint16_t group = pci_device & 0xfff0u;
  if (group == 0x0240u || group == 0x03d0u) {
    a.burst = 0x80;
    a.lwm = 0x480;
    a.cr1b = 0x80;
    a.cr20 = 0x80;
    a.cr47 = 0x04;
    return a;
  }
  a.burst = 512;
  a.lwm = 1536;
  a.cr1b = 4;   // log2(512 >> 5)
  a.cr20 = static_cast<uint8_t>((1536u >> 3) & 0xffu);
  a.cr47 = static_cast<uint8_t>((1536u >> 3) >> 8);
  return a;
}

uint32_t nv30_pll_select(const Nv30Chip& chip, uint32_t now, uint32_t head) {
  uint32_t v = now;
  if (!chip.rankine) v |= dispreg::kSelectUseVpll2True;
  if (chip.chipset < 0x41) v |= dispreg::kSelectRankine;
  v |= head == 0 ? dispreg::kSelectHead0 : dispreg::kSelectHead1;
  return v;
}

Nv30Status nv30_panel_state(const Nv30PanelRequest& q, ev::NvEvoNv04HeadState& s) {
  const ev::NvEvoNv04Mode& m = q.mode;
  const bool order_ok = m.hdisplay >= 1 && m.hsync_start >= m.hdisplay && m.hsync_end > m.hsync_start && m.htotal > m.hsync_end &&
                        m.vdisplay >= 1 && m.vsync_start >= m.vdisplay && m.vsync_end > m.vsync_start && m.vtotal > m.vsync_end && m.vtotal >= 6;
  if (!order_ok) [[unlikely]] return Nv30Status::BadArgument;
  // CRTC start: hdisplay, or hsync_start - porch - 1 when the front porch is below the VBIOS minimum.
  uint32_t crtc = m.hdisplay;
  if (uint32_t{m.hsync_start} - m.hdisplay < q.min_front_porch) {
    if (m.hsync_start < q.min_front_porch + 1u) [[unlikely]] return Nv30Status::BadArgument;
    crtc = m.hsync_start - q.min_front_porch - 1u;
  }
  s.fp_vert[0] = m.vdisplay - 1u;
  s.fp_vert[1] = m.vtotal - 1u;
  s.fp_vert[2] = m.vtotal - 6u;
  s.fp_vert[3] = m.vsync_start - 1u;
  s.fp_vert[4] = m.vsync_end - 1u;
  s.fp_vert[5] = 0;
  s.fp_vert[6] = m.vdisplay - 1u;
  s.fp_horiz[0] = m.hdisplay - 1u;
  s.fp_horiz[1] = m.htotal - 1u;
  s.fp_horiz[2] = crtc;
  s.fp_horiz[3] = m.hsync_start - 1u;
  s.fp_horiz[4] = m.hsync_end - 1u;
  s.fp_horiz[5] = 0;   // hskew 0
  s.fp_horiz[6] = m.hdisplay - 1u;
  const bool hpos = m.polarity_given && !m.hsync_negative;
  const bool vpos = m.polarity_given && !m.vsync_negative;
  uint32_t tg = dispreg::kFpTgDispenPos | dispreg::kFpTgReadProg | dispreg::kFpTgModeNative;
  tg |= hpos ? dispreg::kFpTgHsyncPos : 0u;
  tg |= vpos ? dispreg::kFpTgVsyncPos : 0u;
  tg |= q.width_12bit ? dispreg::kFpTgWidth12 : 0u;
  tg |= q.off_chip && m.clock_khz > kNv30SingleLinkMaxKhz ? dispreg::kFpTgOffChipHighClock : 0u;
  tg |= q.dual_link ? dispreg::kFpTgDualLink : 0u;
  s.fp_tg_control = tg;
  // The picture is shown 1:1: no scaling; bilinear filtering with rounding stays on as the scaler's default; the panel clock powered.
  constexpr uint32_t kScaleBits = tvreg::kFpDebug0XScale | tvreg::kFpDebug0YScale;
  constexpr uint32_t kFilterBits = tvreg::kFpDebug0XBilinear | tvreg::kFpDebug0YBilinear | tvreg::kFpDebug0XRound | tvreg::kFpDebug0YRound;
  uint32_t debug0 = s.fp_debug[0] & ~(kScaleBits | dispreg::kFpDebug0PowerDown | dispreg::kFpDebug0Tmds);
  debug0 |= kFilterBits | (q.kind == Nv30OutputKind::Tmds && !q.off_chip ? dispreg::kFpDebug0Tmds : 0u);
  s.fp_debug[0] = debug0;
  s.fp_debug[1] = 0;
  s.fp_debug[2] = 0;
  s.fp_margin_color = 0;
  if (q.dither) {
    s.fp_dither |= dispreg::kFpDitherEnable;
    for (uint32_t i = 0; i < 3; ++i) s.fp_dither_tables[i] = dispreg::kDitherPatternA;
    for (uint32_t i = 3; i < 6; ++i) s.fp_dither_tables[i] = dispreg::kDitherPatternB;
  } else {
    s.fp_dither &= ~dispreg::kFpDitherEnable;
  }
  return Nv30Status::Ok;
}

// ---- Cursor ----

Nv30Status nv30_cursor_convert(ArrayView<const uint32_t> argb, ArrayView<uint32_t> out) {
  constexpr uint32_t kPixels = kNv30CursorSize * kNv30CursorSize;
  if (argb.size() != kPixels || out.size() != kPixels) [[unlikely]] return Nv30Status::BadArgument;
  for (uint32_t i = 0; i < kPixels; ++i) {
    const uint32_t p = argb[i];
    uint32_t a = p >> 24;
    const uint32_t r = (((p >> 16) & 0xffu) * a + 127u) / 255u;
    const uint32_t g = (((p >> 8) & 0xffu) * a + 127u) / 255u;
    const uint32_t b = ((p & 0xffu) * a + 127u) / 255u;
    a += static_cast<uint32_t>(a - 1u < 254u);   // 1..254 -> 2..255; 0 and 255 kept
    out[i] = a << 24 | r << 16 | g << 8 | b;
  }
  return Nv30Status::Ok;
}

// ---- The display ----

Nv30Status Nv30Display::init(const Nv30DisplaySetup& setup) {
  if (initialized_) return Nv30Status::Ok;
  if (!setup.allocator || !setup.vga || !setup.bios || !setup.scripts || !setup.buses || !setup.chip) [[unlikely]] return Nv30Status::BadArgument;
  setup_ = setup;
  chip_ = *setup.chip;
  if (const Nv30Status s = outputs_.build(setup.dcb); s != Nv30Status::Ok) [[unlikely]] return s;
  heads_ = setup.vga->config().heads > kMaxHeads ? kMaxHeads : setup.vga->config().heads;
  display_.emplace(*setup.vga, *setup.bios, setup.vram_bytes);
  kernel::ScopedMutex guard(lock_);
  if (const ev::NvEvoStatus s = display_.value().init(); s != ev::NvEvoStatus::Ok) [[unlikely]] {
    display_.reset();
    return from_evo(s);
  }
  for (HeadState& h : heads_state_) h = HeadState{};
  for (Nv30TvSense& t : tv_sense_) t = Nv30TvSense{};
  // The PTV block as the VBIOS left it, when the board has an integrated TV output (restored at fini). A block that reads all-ones leaves
  // the integrated TV outputs without an encoder (their mode set answers NoDevice).
  bool integrated_tv = false;
  for (uint32_t i = 0; i < outputs_.output_count(); ++i) {
    const Nv30Output& o = *outputs_.output(i);
    integrated_tv |= o.kind == Nv30OutputKind::Tv && o.dcb.location == 0;
  }
  if (integrated_tv) {
    tv_encoder_.emplace(setup.vga->bar0(), chip_, setup.gpio);
    if (tv_encoder_.value().save() != Nv30Status::Ok) [[unlikely]] tv_encoder_.reset();
  }
  __atomic_store_n(&initialized_, true, __ATOMIC_RELEASE);   // the interrupt sink reads it (Nv30Device::on_interrupt)
  return Nv30Status::Ok;
}

void Nv30Display::fini() {
  if (!initialized_) return;
  detach_channel();
  {
    kernel::ScopedMutex guard(lock_);
    restore_tv();
    (void)display_.value().fini();   // every head is restored whatever one of them answers
    __atomic_store_n(&initialized_, false, __ATOMIC_RELEASE);
    display_.reset();
  }
}

uint32_t Nv30Display::read_edid(uint32_t connector, ByteView out) {
  if (!initialized_) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  return read_edid_locked(connector, out);
}

uint32_t Nv30Display::read_edid_locked(uint32_t connector, ByteView out) {
  const Nv30Connector* c = outputs_.connector(connector);
  if (c == nullptr || c->ddc == Nv30Connector::kNoDdc) return 0;
  INv30DdcBus* bus = setup_.buses->ddc(c->ddc);
  if (bus == nullptr) return 0;
  Nv30DdcI2c adapter(*bus);
  ByteBuffer edid(*setup_.allocator);
  if (!i2c_edid::read(adapter, &edid)) return 0;
  const uint64_t n = edid.size() < out.size() ? edid.size() : out.size();
  if (n == 0) return 0;
  (void)out.first(n).copy_from(edid.view().first(n));
  return static_cast<uint32_t>(n);
}

Nv30Status Nv30Display::detect_output(uint32_t index, const Nv30Output& o, bool* present) {
  *present = false;
  uint32_t dac = 0;
  if (o.kind == Nv30OutputKind::Lvds) {
    *present = true;   // a built-in panel is always there
    return Nv30Status::Ok;
  }
  if (o.kind == Nv30OutputKind::Tmds) return Nv30Status::Ok;   // a digital monitor shows itself through its EDID only
  if (o.kind == Nv30OutputKind::Tv && o.dcb.location != 0) {
    // An external encoder senses its own connector (CH7006 register 0x10); without one answering nothing is there.
    Nv30Ch7006* encoder = ch7006(index, o);
    if (encoder == nullptr) return Nv30Status::Ok;
    Nv30TvSense sense;
    if (const Nv30Status s = encoder->detect(&sense.connector); s != Nv30Status::Ok) [[unlikely]] return s;
    tv_sense_[index] = sense;
    *present = sense.connector != Nv30TvConnector::Unknown;
    return Nv30Status::Ok;
  }
  if (nv30_dac_offset(o.dcb.or_mask, &dac) != Nv30Status::Ok) [[unlikely]] return Nv30Status::Unsupported;
  Nv30DacLoad load(*setup_.vga, chip_, setup_.gpio);
  if (o.kind == Nv30OutputKind::Analog) return load.detect_analog(dac, setup_.dac_load_value, present);
  Nv30TvSense sense;
  const Nv30Status s = load.detect_tv(dac, setup_.tv_dac_load_value, o.dcb.tv_component, 0, &sense);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  tv_sense_[index] = sense;   // the connector and pins the next mode set drives
  *present = sense.connector != Nv30TvConnector::Unknown;
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::detect(uint32_t connector, bool* connected, uint32_t* output) {
  *connected = false;
  *output = kNoOutput;
  if (!initialized_) [[unlikely]] return Nv30Status::BadArgument;
  const Nv30Connector* c = outputs_.connector(connector);
  if (c == nullptr || c->output_count == 0) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  uint8_t edid[i2c_edid::kBlockBytes] = {};
  const uint32_t n = read_edid_locked(connector, ByteView(edid, sizeof edid));
  uint32_t analog = kNoOutput, digital = kNoOutput;
  for (uint32_t k = 0; k < c->output_count; ++k) {
    const Nv30Output& o = *outputs_.output(c->outputs[k]);
    if (o.kind == Nv30OutputKind::Analog && analog == kNoOutput) analog = c->outputs[k];
    if (nv30_output_is_panel(o.kind) && digital == kNoOutput) digital = c->outputs[k];
  }
  if (n >= 21) {
    // Byte 20 bit 7: a digital input. A DVI-I connector drives the output that matches the monitor.
    const bool digital_input = (edid[20] & 0x80u) != 0;
    *connected = true;
    *output = digital_input && digital != kNoOutput ? digital : analog != kNoOutput ? analog : c->outputs[0];
    return Nv30Status::Ok;
  }
  for (uint32_t k = 0; k < c->output_count; ++k) {
    bool present = false;
    const Nv30Status s = detect_output(c->outputs[k], *outputs_.output(c->outputs[k]), &present);
    if (s != Nv30Status::Ok) [[unlikely]] return s;
    if (present) {
      *connected = true;
      *output = c->outputs[k];
      return Nv30Status::Ok;
    }
  }
  return Nv30Status::Ok;
}

uint32_t Nv30Display::output_head_bits(const Nv30Output& o) const { return o.dcb.heads & ((1u << heads_) - 1u); }

Nv30Status Nv30Display::check_mode(const Nv30Output& o, uint32_t head, const ev::NvEvoNv04Mode& m, bool* dual_link) const {
  *dual_link = false;
  if (head >= heads_ || (output_head_bits(o) & (1u << head)) == 0) [[unlikely]] return Nv30Status::BadArgument;
  if (m.clock_khz == 0 || m.hdisplay == 0 || m.vdisplay == 0) [[unlikely]] return Nv30Status::BadArgument;
  switch (o.kind) {
    case Nv30OutputKind::Analog:
      if (o.dcb.crt_max_khz != 0 && m.clock_khz > o.dcb.crt_max_khz) [[unlikely]] return Nv30Status::BadArgument;
      return Nv30Status::Ok;
    case Nv30OutputKind::Tv:
      return check_tv_mode(o, m);
    case Nv30OutputKind::Tmds:
      if (m.clock_khz > kNv30SingleLinkMaxKhz) {
        // Off chip the SiI 164 decides (its partner); on chip the DCB entry must allow dual link.
        if (o.dcb.location == 0 && !o.dcb.dual_link) [[unlikely]] return Nv30Status::BadArgument;
        *dual_link = o.dcb.location == 0;
      }
      return Nv30Status::Ok;
    case Nv30OutputKind::Lvds: {
      vb::NvVbiosLvdsPanel panel;
      if (setup_.scripts->lvds_panel(m.clock_khz, o.dcb.or_mask, &panel)) *dual_link = panel.dual_link;
      return Nv30Status::Ok;
    }
  }
  return Nv30Status::BadArgument;
}

Nv30Status Nv30Display::check_surface(const Nv30Surface& f, const ev::NvEvoNv04Mode& m) const {
  const bool depth_ok = f.depth == 8 || f.depth == 15 || f.depth == 16 || f.depth == 24;
  if (!depth_ok) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t bpp = ev::nv_evo_nv04_bytes_per_pixel(f.depth);
  if (f.pitch == 0 || f.pitch % kNv30ScanoutPitchAlign != 0 || f.pitch > kNv30MaxPitchBytes) [[unlikely]] return Nv30Status::BadArgument;
  if (f.width < m.hdisplay || f.height < m.vdisplay || uint64_t{f.width} * bpp > f.pitch || (f.offset & 3u) != 0) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint64_t bytes = uint64_t{f.pitch} * f.height;
  if (f.offset > setup_.vram_bytes || bytes > setup_.vram_bytes - f.offset) [[unlikely]] return Nv30Status::BadArgument;
  return Nv30Status::Ok;
}

void Nv30Display::route_dac(const Nv30Output& o, uint32_t head) {
  driver::IRegisterSpace& r = setup_.vga->bar0();
  uint32_t dac = 0;
  if (nv30_dac_offset(o.dcb.or_mask, &dac) != Nv30Status::Ok) [[unlikely]] return;
  uint32_t v = r.read32(dispreg::kDacClk + dac);
  v = (v & ~(dispreg::kDacClkHead | dispreg::kDacClkEnable)) | head << 8 | dispreg::kDacClkEnable;
  if (!chip_.rankine) v &= ~dispreg::kDacClkTvMask;   // the TV bits only for a TV output (Curie)
  r.write32(dispreg::kDacClk + dac, v);
  // Another analog output on this head moves to the other head.
  const uint32_t other = dac == 0 ? dispreg::kSecondDac : 0u;
  bool exists = false;
  for (uint32_t i = 0; i < outputs_.output_count(); ++i) {
    const Nv30Output& x = *outputs_.output(i);
    uint32_t off = 0;
    exists |= (x.kind == Nv30OutputKind::Analog || x.kind == Nv30OutputKind::Tv) && nv30_dac_offset(x.dcb.or_mask, &off) == Nv30Status::Ok &&
              off == other;
  }
  if (!exists || heads_ < 2) return;
  const uint32_t w = r.read32(dispreg::kDacClk + other);
  if ((w & dispreg::kDacClkEnable) != 0 && ((w >> 8) & 1u) == head) r.write32(dispreg::kDacClk + other, w ^ dispreg::kDacClkHead);
}

void Nv30Display::write_tmds(uint32_t block, uint8_t reg, uint8_t value) {
  driver::IRegisterSpace& r = setup_.vga->bar0();
  const uint32_t base = block * dispreg::kHeadStride;
  r.write32(dispreg::kTmdsData + base, value);
  r.write32(dispreg::kTmdsControl + base, reg);
}

void Nv30Display::route_tmds(const Nv30Output& o, uint32_t head, bool dual_link) {
  // The on-chip transmitter of OR A sits in head 0's RAMDAC block, that of OR C in head 1's.
  const uint32_t block = (o.dcb.or_mask & 0x4u) != 0 ? 1u : 0u;
  const uint8_t value = static_cast<uint8_t>((block == head ? dispreg::kTmdsOwnHead : dispreg::kTmdsOtherHead) |
                                             (o.kind == Nv30OutputKind::Lvds ? dispreg::kTmdsLvds : 0u));
  write_tmds(block, dispreg::kTmdsRouting, value);
  if (dual_link) {
    // The second link: the indirect pair at +8, the same value with bit 3 inverted.
    driver::IRegisterSpace& r = setup_.vga->bar0();
    const uint32_t base = block * dispreg::kHeadStride + 8u;
    r.write32(dispreg::kTmdsData + base, value ^ dispreg::kTmdsSecondLink);
    r.write32(dispreg::kTmdsControl + base, dispreg::kTmdsRouting);
  }
}

Nv30Status Nv30Display::finish_output(const Nv30Output& o, uint32_t head, uint32_t khz, bool dual_link) {
  if (o.kind == Nv30OutputKind::Tmds) {
    bool script_dual = false;
    if (const Nv30Status s = setup_.scripts->run_tmds(o.dcb, head, khz, &script_dual); s != Nv30Status::Ok) [[unlikely]] return s;
    (void)script_dual;   // the binding came from the DCB and the clock above (dual_link)
  } else if (o.kind == Nv30OutputKind::Lvds) {
    if (const Nv30Status s = setup_.scripts->run_lvds(vb::NvVbiosLvdsOp::PanelOn, o.dcb, head, khz); s != Nv30Status::Ok) [[unlikely]] return s;
  }
  (void)dual_link;
  uint32_t dac = 0;
  if (nv30_dac_offset(o.dcb.or_mask, &dac) == Nv30Status::Ok) {
    setup_.vga->bar0().write32(dispreg::kTestControl + dac, chip_.chipset < 0x44 ? dispreg::kTestControlEarly : dispreg::kTestControlLate);
  }
  if (o.kind == Nv30OutputKind::Tmds && o.dcb.location != 0) {
    INv30I2cBus* bus = setup_.buses->primary();
    if (bus == nullptr) [[unlikely]] return Nv30Status::NoDevice;
    // The DCB's slave address when it names a SiI 164 address, else the two the transmitter strap allows (I2cDevices.md).
    const uint8_t named = o.dcb.tmds_slave;
    const uint8_t candidates[3] = {named, 0x38, 0x3a};
    for (uint32_t i = (named >= 0x38 && named <= 0x3b) ? 0u : 1u; i < 3; ++i) {
      Nv30Sil164 sil(*bus, candidates[i]);
      if (sil.probe() != Nv30Status::Ok) continue;
      if (const Nv30Status s = sil.check_clock(khz); s != Nv30Status::Ok) [[unlikely]] return s;
      return sil.program(khz);
    }
    return Nv30Status::NoDevice;
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::set_mode(uint32_t head, uint32_t output, const ev::NvEvoNv04Mode& mode, const Nv30Surface& surface) {
  if (!initialized_) [[unlikely]] return Nv30Status::BadArgument;
  const Nv30Output* o = outputs_.output(output);
  if (o == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  bool dual_link = false;
  if (const Nv30Status s = check_mode(*o, head, mode, &dual_link); s != Nv30Status::Ok) [[unlikely]] return s;
  if (const Nv30Status s = check_surface(surface, mode); s != Nv30Status::Ok) [[unlikely]] return s;
  ev::NvEvoNv04Display& d = display_.value();
  driver::IRegisterSpace& r = setup_.vga->bar0();
  if (r.read32(dispreg::kStart + head * dispreg::kHeadStride) == 0xffffffffu) [[unlikely]] return Nv30Status::NoDevice;
  if (const Nv30Status s = dac_conflict(*o, head); s != Nv30Status::Ok) [[unlikely]] return s;
  if (o->kind == Nv30OutputKind::Tv) {
    return o->dcb.location == 0 ? set_tv_mode(head, output, *o, mode, surface) : set_external_tv_mode(head, output, *o, mode, surface);
  }

  ev::NvEvoNv04HeadState base = d.saved(head);
  const bool panel = nv30_output_is_panel(o->kind);
  if (panel) {
    Nv30PanelRequest p;
    p.mode = mode;
    p.kind = o->kind;
    p.off_chip = o->dcb.location != 0;
    p.dual_link = dual_link;
    p.width_12bit = (r.read32(dispreg::kPextdevBoot0) & dispreg::kStrapFp12Bit) != 0;
    p.min_front_porch = setup_.scripts->min_front_porch();
    vb::NvVbiosLvdsPanel lvds;
    p.dither = o->kind == Nv30OutputKind::Lvds && setup_.scripts->lvds_panel(mode.clock_khz, o->dcb.or_mask, &lvds) && !lvds.bpp24;
    if (const Nv30Status s = nv30_panel_state(p, base); s != Nv30Status::Ok) [[unlikely]] return s;
    base.cr[nv04::cr::kLcd] = static_cast<uint8_t>(base.cr[nv04::cr::kLcd] | 0x01u);
  } else {
    base.cr[nv04::cr::kLcd] = static_cast<uint8_t>(base.cr[nv04::cr::kLcd] & ~0x3bu);
  }

  const ev::NvEvoNv04Output kind = o->kind == Nv30OutputKind::Lvds ? ev::NvEvoNv04Output::Lvds
                                   : o->kind == Nv30OutputKind::Tmds ? ev::NvEvoNv04Output::Tmds
                                                                     : ev::NvEvoNv04Output::Analog;
  ev::NvEvoNv04HeadState next;
  if (const Nv30Status s = compute_head(head, kind, panel && o->dcb.location != 0, mode, surface, base, next); s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  HeadState& h = heads_state_[head];
  h.active = false;
  if (const ev::NvEvoStatus s = d.prepare(head); s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  if (const ev::NvEvoStatus s = d.commit(head, next); s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  if (o->kind == Nv30OutputKind::Analog) route_dac(*o, head);
  else if (panel && o->dcb.location == 0) route_tmds(*o, head, dual_link);
  if (const Nv30Status s = finish_output(*o, head, mode.clock_khz, dual_link); s != Nv30Status::Ok) [[unlikely]] {
    (void)d.set_dpms(head, ev::NvEvoDpms::Off);
    return s;
  }
  head_set(head, output, mode, surface, next);
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::compute_head(uint32_t head, ev::NvEvoNv04Output kind, bool off_chip, const ev::NvEvoNv04Mode& mode, const Nv30Surface& surface,
                                     const ev::NvEvoNv04HeadState& base, ev::NvEvoNv04HeadState& next) {
  ev::NvEvoNv04ModeRequest q;
  q.head = head;
  q.mode = mode;
  q.output = kind;
  q.off_chip = off_chip;
  q.fb_offset = surface.offset;
  q.pitch = surface.pitch;
  q.depth = surface.depth;
  q.arb = nv30_fifo_values(setup_.pci_device);
  const uint32_t select_now = setup_.vga->bar0().read32(dispreg::kPllCoeffSelect);
  const ev::NvEvoStatus s = ev::nv_evo_nv04_compute(setup_.vga->config(), q, base, display_.value().saved(0), select_now, next);
  if (s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  next.pll_select = nv30_pll_select(chip_, select_now, head);
  const HeadState& h = heads_state_[head];
  if (h.palette_set) {
    for (uint32_t i = 0; i < kNv30PaletteBytes; ++i) next.palette[i] = h.palette[i];
  } else if (surface.depth != 8) {
    for (uint32_t i = 0; i < kNv30PaletteBytes; ++i) next.palette[i] = static_cast<uint8_t>(i / 3);   // the identity gamma ramp
  }
  return Nv30Status::Ok;
}

void Nv30Display::head_set(uint32_t head, uint32_t output, const ev::NvEvoNv04Mode& mode, const Nv30Surface& surface, const ev::NvEvoNv04HeadState& next) {
  HeadState& h = heads_state_[head];
  h.active = true;
  h.output = output;
  h.mode = mode;
  h.surface = surface;
  h.fp_tg_control = next.fp_tg_control;
  h.state = next;
}

// ---- TV outputs (section 12 "TV encoder (PTV)" and "External I2C devices") ----

namespace {

// CR28 bit 7: a digital or TV output (section 12 CR table); CR33's routing bits.
constexpr uint8_t kCr28Slaved = 0x80, kCr33Routing = 0x3b;
// TMDS indirect register 0x04 bit 3: the transmitter takes the pixels of the head other than its block's (kTmdsOtherHead ^ kTmdsOwnHead).
constexpr uint8_t kTmdsOtherHeadBit = dispreg::kTmdsOtherHead ^ dispreg::kTmdsOwnHead;

ev::NvEvoNv04Mode ch7006_timing(const Nv30Ch7006HeadMode& h) {
  ev::NvEvoNv04Mode m;
  m.clock_khz = h.clock_khz;
  m.hdisplay = h.hdisplay;
  m.hsync_start = h.hsync_start;
  m.hsync_end = h.hsync_end;
  m.htotal = h.htotal;
  m.vdisplay = h.vdisplay;
  m.vsync_start = h.vsync_start;
  m.vsync_end = h.vsync_end;
  m.vtotal = h.vtotal;
  m.polarity_given = true;
  m.hsync_negative = m.vsync_negative = !h.positive_sync;
  return m;
}

bool is_dac_user(const Nv30Output& o) {
  return o.kind == Nv30OutputKind::Analog || (o.kind == Nv30OutputKind::Tv && o.dcb.location == 0);
}

}  // namespace

Nv30Status Nv30Display::set_tv_settings(const Nv30TvSettings& t) {
  const bool bad = (t.overscan > 100) | (t.flicker > 100) | (t.saturation > 100) | (t.hue > 100) |
                   (static_cast<uint32_t>(t.standard) >= kNv30TvStandards) |
                   (static_cast<uint32_t>(t.connector) > static_cast<uint32_t>(Nv30TvConnector::Scart));
  if (bad) [[unlikely]] return Nv30Status::BadArgument;
  if (const Nv30Status s = nv30_ch7006_check_settings(t.ch7006); s != Nv30Status::Ok) [[unlikely]] return s;
  kernel::ScopedMutex guard(lock_);
  tv_settings_ = t;
  return Nv30Status::Ok;
}

Nv30TvSettings Nv30Display::tv_settings() {
  kernel::ScopedMutex guard(lock_);
  return tv_settings_;
}

Nv30Ch7006* Nv30Display::ch7006(uint32_t index, const Nv30Output& o) {
  if (index >= Nv30OutputList::kMaxOutputs || o.kind != Nv30OutputKind::Tv || o.dcb.location == 0) [[unlikely]] return nullptr;
  Optional<Nv30Ch7006>& slot = ch7006_[index];
  if (slot.has_value()) return &slot.value();
  // Linux probes for a CH7006 only, whatever encoder the DCB entry names (section 12 "Which outputs"); a miss is probed again next time.
  INv30I2cBus* bus = setup_.buses->i2c(o.dcb.i2c_index);
  if (bus == nullptr) return nullptr;
  Nv30Ch7006& encoder = slot.emplace(*bus);
  if (encoder.probe() != Nv30Status::Ok) {
    slot.reset();
    return nullptr;
  }
  return &encoder;
}

Nv30TvConnector Nv30Display::tv_connector(uint32_t index) const {
  if (tv_settings_.connector != Nv30TvConnector::Unknown) return tv_settings_.connector;
  return index < Nv30OutputList::kMaxOutputs ? tv_sense_[index].connector : Nv30TvConnector::Unknown;
}

Nv30Status Nv30Display::check_tv_mode(const Nv30Output& o, const ev::NvEvoNv04Mode& m) const {
  if (o.dcb.location == 0) return nv30_tv_check_mode(tv_settings_.standard, m);
  // A CH7006 output runs exactly one of the encoder's modes of the norm (its totals, sync position and polarity).
  const Nv30Ch7006Settings& c = tv_settings_.ch7006;
  const Nv30Ch7006ModeRow* row = nv30_ch7006_find_mode(c.norm, m.clock_khz, static_cast<uint16_t>(m.hdisplay), static_cast<uint16_t>(m.vdisplay),
                                                       static_cast<uint16_t>(m.htotal), static_cast<uint16_t>(m.vtotal));
  if (row == nullptr || !nv30_ch7006_mode_offered(*row, c.norm, c.scale)) [[unlikely]] return Nv30Status::BadArgument;
  Nv30Ch7006HeadMode h;
  if (const Nv30Status s = nv30_ch7006_head_mode(*row, &h); s != Nv30Status::Ok) [[unlikely]] return s;
  const ev::NvEvoNv04Mode want = ch7006_timing(h);
  const bool sync_differs = (m.hsync_start != want.hsync_start) | (m.hsync_end != want.hsync_end) | (m.vsync_start != want.vsync_start) |
                            (m.vsync_end != want.vsync_end) | m.interlaced | m.double_scan;
  const bool polarity_differs = m.polarity_given && (m.hsync_negative != want.hsync_negative || m.vsync_negative != want.vsync_negative);
  if (sync_differs || polarity_differs) [[unlikely]] return Nv30Status::BadArgument;
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::dac_conflict(const Nv30Output& o, uint32_t head) const {
  // The integrated encoder shares the analog OR of its DAC and cannot be used while that DAC drives a VGA monitor (section 12 "Which
  // encoder"), nor the VGA output while the TV takes the DAC.
  if (!is_dac_user(o)) return Nv30Status::Ok;
  uint32_t dac = 0;
  if (nv30_dac_offset(o.dcb.or_mask, &dac) != Nv30Status::Ok) return Nv30Status::Ok;
  for (uint32_t h = 0; h < heads_; ++h) {
    if (h == head || !heads_state_[h].active) continue;
    const Nv30Output& x = *outputs_.output(heads_state_[h].output);
    uint32_t other = 0;
    const bool shares = is_dac_user(x) && nv30_dac_offset(x.dcb.or_mask, &other) == Nv30Status::Ok && other == dac;
    if (shares && x.kind != o.kind) [[unlikely]] return Nv30Status::Busy;
  }
  return Nv30Status::Ok;
}

void Nv30Display::move_idle_panels(uint32_t head) {
  // Step 1 for a CTV standard: an on-chip TMDS/LVDS transmitter still bound to this head and not driving the other head moves there.
  if (heads_ < 2) return;
  driver::IRegisterSpace& r = setup_.vga->bar0();
  const uint32_t other = head ^ 1u;
  bool done[2] = {false, false};
  for (uint32_t i = 0; i < outputs_.output_count(); ++i) {
    const Nv30Output& o = *outputs_.output(i);
    if (!nv30_output_is_panel(o.kind) || o.dcb.location != 0) continue;
    const uint32_t block = (o.dcb.or_mask & 0x4u) != 0 ? 1u : 0u;
    const bool in_use = heads_state_[other].active && heads_state_[other].output == i;
    if (done[block] || in_use) continue;
    done[block] = true;
    const uint32_t base = block * dispreg::kHeadStride;
    r.write32(dispreg::kTmdsControl + base, dispreg::kTmdsRouting | dispreg::kTmdsReadBit);
    const uint8_t value = static_cast<uint8_t>(r.read32(dispreg::kTmdsData + base));
    const uint32_t bound = (value & kTmdsOtherHeadBit) != 0 ? block ^ 1u : block;
    if (bound == head) write_tmds(block, dispreg::kTmdsRouting, static_cast<uint8_t>(value ^ kTmdsOtherHeadBit));
  }
}

Nv30Status Nv30Display::set_tv_mode(uint32_t head, uint32_t output, const Nv30Output& o, const ev::NvEvoNv04Mode& mode, const Nv30Surface& surface) {
  if (!tv_encoder_.has_value()) [[unlikely]] return Nv30Status::NoDevice;
  Nv30TvRequest q;
  q.standard = tv_settings_.standard;
  q.head = head;
  if (const Nv30Status s = nv30_dac_offset(o.dcb.or_mask, &q.dac_offset); s != Nv30Status::Ok) [[unlikely]] return s;
  q.connector = tv_connector(output);
  q.pins = tv_sense_[output].pins;
  q.overscan = tv_settings_.overscan;
  q.flicker = tv_settings_.flicker;
  q.saturation = tv_settings_.saturation;
  q.hue = tv_settings_.hue;
  q.crtc = mode;
  Nv30TvState st;
  if (const Nv30Status s = nv30_tv_compute(q, &st); s != Nv30Status::Ok) [[unlikely]] return s;

  ev::NvEvoNv04Display& d = display_.value();
  Nv30TvEncoder& encoder = tv_encoder_.value();
  HeadState& h = heads_state_[head];
  // Step 1: the encoder off, the head's flat-panel generator all disabled, idle panels off this head for CTV.
  h.active = false;
  if (const Nv30Status s = encoder.prepare(st); s != Nv30Status::Ok) [[unlikely]] return s;
  if (st.ctv) move_idle_panels(head);
  // Steps 3 and 4: the head state, with CR53/CR54, 0x680630, TV_SETUP, 0x6808c0, the FP registers, CR33 (CTV) and the encoder's clock.
  ev::NvEvoNv04HeadState base = d.saved(head);
  base.cr[nv04::cr::kLcd] = static_cast<uint8_t>(base.cr[nv04::cr::kLcd] & ~kCr33Routing);
  ev::NvEvoNv04HeadState next;
  if (const Nv30Status s = compute_head(head, ev::NvEvoNv04Output::Analog, false, mode, surface, base, next); s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  nv30_tv_head_state(st, next);
  next.cr[nv04::cr::kPixel] = static_cast<uint8_t>(next.cr[nv04::cr::kPixel] | kCr28Slaved);
  if (const ev::NvEvoStatus s = d.prepare(head); s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  // Step 2: DACCLK selects the TV path (PTV or CTV) of the DAC.
  Nv30Status s = encoder.route_dac(st);
  if (s == Nv30Status::Ok) s = from_evo(d.commit(head, next));
  // Steps 6 and 7: the encoder state, TEST_CONTROL, DPMS on.
  if (s == Nv30Status::Ok) s = encoder.load(st);
  if (s == Nv30Status::Ok) s = encoder.commit();
  if (s != Nv30Status::Ok) [[unlikely]] {
    (void)d.set_dpms(head, ev::NvEvoDpms::Off);
    return s;
  }
  head_set(head, output, mode, surface, next);
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::set_external_tv_mode(uint32_t head, uint32_t output, const Nv30Output& o, const ev::NvEvoNv04Mode& mode,
                                             const Nv30Surface& surface) {
  Nv30Ch7006* encoder = ch7006(output, o);
  if (encoder == nullptr) [[unlikely]] return Nv30Status::NoDevice;
  ev::NvEvoNv04Display& d = display_.value();
  HeadState& h = heads_state_[head];
  const Nv30TvConnector connector = tv_connector(output);
  const bool drives_panel = (h.active && nv30_output_is_panel(outputs_.output(h.output)->kind)) || (d.saved(head).cr[nv04::cr::kLcd] & 1u) != 0;
  // Step 1: DPMS off (the encoder powered down once it has a mode, the head's TV clock selects cleared), then the head bound to the TV.
  h.active = false;
  Nv30ExternalTvHead tv(*setup_.vga);
  if (encoder->set_power(false, connector) == Nv30Status::Timeout) [[unlikely]] return Nv30Status::Timeout;   // Unsupported: no mode yet
  if (const Nv30Status s = tv.set_clock_select(head, false); s != Nv30Status::Ok) [[unlikely]] return s;
  if (const Nv30Status s = tv.bind(head, drives_panel); s != Nv30Status::Ok) [[unlikely]] return s;
  // Step 2: the CRTC runs the encoder's mode, with the TV timing registers and the CR49 binding in the head state.
  ev::NvEvoNv04HeadState base = d.saved(head);
  base.cr[nv04::cr::kLcd] = static_cast<uint8_t>(base.cr[nv04::cr::kLcd] & ~kCr33Routing);
  ev::NvEvoNv04HeadState next;
  if (const Nv30Status s = compute_head(head, ev::NvEvoNv04Output::Analog, false, mode, surface, base, next); s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  Nv30ExternalTvHead::head_state(static_cast<uint16_t>(mode.htotal), static_cast<uint16_t>(mode.vtotal), next);
  next.cr[nv04::cr::kPixel] = static_cast<uint8_t>(next.cr[nv04::cr::kPixel] | kCr28Slaved);
  if (const ev::NvEvoStatus s = d.prepare(head); s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  Nv30Status s = from_evo(d.commit(head, next));
  // The encoder's mode set (powered down), then step 3: the head's clock from the encoder, CR1A bit 7, the encoder's power register.
  Nv30Ch7006HeadMode hm;
  hm.clock_khz = mode.clock_khz;
  hm.hdisplay = static_cast<uint16_t>(mode.hdisplay);
  hm.hsync_start = static_cast<uint16_t>(mode.hsync_start);
  hm.hsync_end = static_cast<uint16_t>(mode.hsync_end);
  hm.htotal = static_cast<uint16_t>(mode.htotal);
  hm.vdisplay = static_cast<uint16_t>(mode.vdisplay);
  hm.vsync_start = static_cast<uint16_t>(mode.vsync_start);
  hm.vsync_end = static_cast<uint16_t>(mode.vsync_end);
  hm.vtotal = static_cast<uint16_t>(mode.vtotal);
  hm.positive_sync = mode.polarity_given && !mode.hsync_negative;
  if (s == Nv30Status::Ok) s = encoder->mode_set(hm, tv_settings_.ch7006, connector, false);
  if (s == Nv30Status::Ok) s = tv.set_clock_select(head, true);
  if (s == Nv30Status::Ok) s = encoder->set_power(true, connector);
  if (s != Nv30Status::Ok) [[unlikely]] {
    (void)tv.set_clock_select(head, false);
    (void)d.set_dpms(head, ev::NvEvoDpms::Off);
    return s;
  }
  head_set(head, output, mode, surface, next);
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::tv_dpms(uint32_t head, const Nv30Output& o, bool on) {
  if (o.dcb.location == 0) {
    if (!tv_encoder_.has_value()) [[unlikely]] return Nv30Status::NoDevice;
    return tv_encoder_.value().set_dpms(on, false);   // dac_conflict keeps a VGA monitor off a DAC the TV uses
  }
  const uint32_t index = heads_state_[head].output;
  Nv30Ch7006* encoder = index < Nv30OutputList::kMaxOutputs && ch7006_[index].has_value() ? &ch7006_[index].value() : nullptr;
  if (encoder == nullptr) [[unlikely]] return Nv30Status::NoDevice;
  Nv30ExternalTvHead tv(*setup_.vga);
  const Nv30TvConnector connector = tv_connector(index);
  if (on) {
    if (const Nv30Status s = tv.set_clock_select(head, true); s != Nv30Status::Ok) [[unlikely]] return s;
    return encoder->set_power(true, connector);
  }
  const Nv30Status power = encoder->set_power(false, connector);
  const Nv30Status select = tv.set_clock_select(head, false);
  return power != Nv30Status::Ok ? power : select;
}

uint32_t Nv30Display::tv_modes(uint32_t output, ArrayView<Nv30Mode> out) {
  if (!initialized_) [[unlikely]] return 0;
  const Nv30Output* o = outputs_.output(output);
  if (o == nullptr || o->kind != Nv30OutputKind::Tv) return 0;
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  if (o->dcb.location == 0) {
    const Nv30TvStandard standard = tv_settings_.standard;
    Nv30Mode m;
    if (nv30_tv_is_ctv(standard)) {
      // The standard's own output mode; the smaller CVT modes Linux adds need a CVT generator (R7).
      if (out.size() != 0 && nv30_tv_output_mode(standard, &m.timing) == Nv30Status::Ok) {
        m.refresh_millihz = nv30_refresh_millihz(m.timing);
        m.preferred = true;
        out[n++] = m;
      }
      return n;
    }
    for (uint32_t i = 0; i < kNv30TvSdModes && n < out.size(); ++i) {
      if (nv30_tv_sd_mode(standard, i, &m.timing) != Nv30Status::Ok) [[unlikely]] break;
      m.refresh_millihz = nv30_refresh_millihz(m.timing);
      out[n++] = m;
    }
    return n;
  }
  if (ch7006(output, *o) == nullptr) return 0;
  const Nv30Ch7006Settings& c = tv_settings_.ch7006;
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList) {
    if (n >= out.size()) break;
    Nv30Ch7006HeadMode h;
    if (!nv30_ch7006_mode_offered(row, c.norm, c.scale) || nv30_ch7006_head_mode(row, &h) != Nv30Status::Ok) continue;
    Nv30Mode m;
    m.timing = ch7006_timing(h);
    m.refresh_millihz = nv30_refresh_millihz(m.timing);
    out[n++] = m;
  }
  return n;
}

void Nv30Display::restore_tv() {
  // The encoders back as the VBIOS left them (before the heads are).
  if (tv_encoder_.has_value()) (void)tv_encoder_.value().restore();
  tv_encoder_.reset();
  for (Optional<Nv30Ch7006>& slot : ch7006_) {
    if (slot.has_value()) (void)slot.value().restore();
    slot.reset();
  }
}

Nv30Status Nv30Display::disable(uint32_t head) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  HeadState& h = heads_state_[head];
  if (h.active && outputs_.output(h.output)->kind == Nv30OutputKind::Tv) {
    if (const Nv30Status s = tv_dpms(head, *outputs_.output(h.output), false); s != Nv30Status::Ok) [[unlikely]] {
      h.active = false;
      (void)display_.value().set_dpms(head, ev::NvEvoDpms::Off);
      return s;
    }
  }
  if (const ev::NvEvoStatus s = display_.value().set_dpms(head, ev::NvEvoDpms::Off); s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  if (h.active) {
    const Nv30Output& o = *outputs_.output(h.output);
    if (nv30_output_is_panel(o.kind)) {
      setup_.vga->bar0().write32(dispreg::kFpTgControl + head * dispreg::kHeadStride, dispreg::kFpTgDisabled);
      setup_.vga->time().delay_us(kNv30PanelOffSettleUs);
    }
    if (o.kind == Nv30OutputKind::Lvds) {
      if (const Nv30Status s = setup_.scripts->run_lvds(vb::NvVbiosLvdsOp::PanelOff, o.dcb, head, h.mode.clock_khz); s != Nv30Status::Ok)
          [[unlikely]] {
        h.active = false;
        return s;
      }
    }
  }
  h.active = false;
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::set_scanout(uint32_t head, const Nv30Surface& surface, uint32_t x, uint32_t y) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  HeadState& h = heads_state_[head];
  if (!h.active) [[unlikely]] return Nv30Status::BadArgument;
  if (const Nv30Status s = check_surface(surface, h.mode); s != Nv30Status::Ok) [[unlikely]] return s;
  if (x > surface.width - h.mode.hdisplay || y > surface.height - h.mode.vdisplay) [[unlikely]] return Nv30Status::BadArgument;
  const ev::NvEvoStatus s =
      display_.value().set_scanout(head, surface.offset, surface.pitch, surface.depth, x, y, nv30_fifo_values(setup_.pci_device));
  if (s != ev::NvEvoStatus::Ok) [[unlikely]] return from_evo(s);
  h.surface = surface;
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::set_dpms(uint32_t head, Nv30Dpms state) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  HeadState& h = heads_state_[head];
  if (!h.active) [[unlikely]] return Nv30Status::BadArgument;
  const Nv30Output& o = *outputs_.output(h.output);
  const bool panel = nv30_output_is_panel(o.kind);
  const bool tv = o.kind == Nv30OutputKind::Tv;
  driver::IRegisterSpace& r = setup_.vga->bar0();
  const uint32_t tg = dispreg::kFpTgControl + head * dispreg::kHeadStride;
  if (state == Nv30Dpms::On && panel) r.write32(tg, h.fp_tg_control);
  // A TV encoder goes off before its head and on after it (section 12 "DPMS" of PTV; the CH7006's power register after the clock selects).
  if (tv && state != Nv30Dpms::On) {
    if (const Nv30Status s = tv_dpms(head, o, false); s != Nv30Status::Ok) [[unlikely]] return s;
  }
  constexpr ev::NvEvoDpms kMap[4] = {ev::NvEvoDpms::On, ev::NvEvoDpms::Standby, ev::NvEvoDpms::Suspend, ev::NvEvoDpms::Off};
  if (const ev::NvEvoStatus s = display_.value().set_dpms(head, kMap[static_cast<uint32_t>(state) & 3u]); s != ev::NvEvoStatus::Ok) [[unlikely]] {
    return from_evo(s);
  }
  if (tv && state == Nv30Dpms::On) return tv_dpms(head, o, true);
  if (state != Nv30Dpms::On && panel) {
    r.write32(tg, dispreg::kFpTgDisabled);
    setup_.vga->time().delay_us(kNv30PanelOffSettleUs);
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30Display::set_palette(uint32_t head, ArrayView<const uint8_t> rgb) {
  if (!initialized_ || head >= heads_ || rgb.size() != kNv30PaletteBytes) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  HeadState& h = heads_state_[head];
  for (uint32_t i = 0; i < kNv30PaletteBytes; ++i) h.palette[i] = rgb[i];
  h.palette_set = true;
  if (!h.active) return Nv30Status::Ok;   // loaded with the next mode set
  for (uint32_t i = 0; i < kNv30PaletteBytes; ++i) h.state.palette[i] = rgb[i];
  return from_evo(setup_.vga->write_palette(head, rgb));
}

Nv30Status Nv30Display::set_cursor(uint32_t head, ArrayView<const uint32_t> argb, ArrayView<uint32_t> memory, uint32_t vram_offset) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  if (vram_offset % kNv30CursorAlign != 0 || vram_offset > setup_.vram_bytes || kNv30CursorBytes > setup_.vram_bytes - vram_offset) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (const Nv30Status s = nv30_cursor_convert(argb, memory); s != Nv30Status::Ok) [[unlikely]] return s;
  kernel::ScopedMutex guard(lock_);
  const bool double_scan = heads_state_[head].active && heads_state_[head].mode.double_scan;
  return from_evo(display_.value().set_cursor(head, vram_offset, true, double_scan));
}

Nv30Status Nv30Display::show_cursor(uint32_t head, bool visible) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  return from_evo(display_.value().show_cursor(head, visible));
}

Nv30Status Nv30Display::move_cursor(uint32_t head, int32_t x, int32_t y) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(lock_);
  return from_evo(display_.value().move_cursor(head, x, y));
}

// ---- Vblank and page flips ----

Nv30Status Nv30Display::attach_channel(INv30FlipChannel* channel) {
  if (channel == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  kernel::ScopedMutex guard(flip_lock_);
  if (channel_ == channel) return Nv30Status::Ok;
  // Flip set-up on the image-blit object (section 12 "Vblank and page flips").
  const uint32_t setup_words[3] = {0, 1, 2};
  if (const Nv30Status s = channel->method(kNv30SubchannelBlit, 0x0120, ArrayView<const uint32_t>(setup_words, 3)); s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  channel->kick();
  channel_ = channel;
  flip_first_ = flip_count_ = 0;
  return Nv30Status::Ok;
}

void Nv30Display::detach_channel() {
  kernel::ScopedMutex guard(flip_lock_);
  channel_ = nullptr;
  flip_first_ = flip_count_ = 0;
}

Nv30Status Nv30Display::queue_flip(uint32_t head, uint32_t offset, uint32_t* sequence) {
  if (!initialized_ || head >= heads_) [[unlikely]] return Nv30Status::BadArgument;
  uint32_t start = 0;
  {
    kernel::ScopedMutex guard(lock_);
    const HeadState& h = heads_state_[head];
    if (!h.active) [[unlikely]] return Nv30Status::BadArgument;
    const uint64_t bytes = uint64_t{h.surface.pitch} * h.surface.height;
    if ((offset & 3u) != 0 || offset > setup_.vram_bytes || bytes > setup_.vram_bytes - offset) [[unlikely]] return Nv30Status::BadArgument;
    if (ev::nv_evo_nv04_start_address(offset, h.surface.pitch, 0, 0, h.surface.depth, start) != ev::NvEvoStatus::Ok) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
  }
  kernel::ScopedMutex guard(flip_lock_);
  if (channel_ == nullptr) [[unlikely]] return Nv30Status::NoDevice;
  if (flip_count_ >= kFlipQueue) [[unlikely]] return Nv30Status::Busy;
  // Ten words: four blit methods and PAGE_FLIP, each a header and one data word; reserved together so none of them can block halfway.
  if (const Nv30Status s = channel_->reserve_words(10); s != Nv30Status::Ok) [[unlikely]] return s;
  const uint32_t zero = 0, head_word = head;
  const ArrayView<const uint32_t> z(&zero, 1), hw(&head_word, 1);
  Nv30Status s = channel_->method(kNv30SubchannelBlit, 0x012c, z);
  if (s == Nv30Status::Ok) s = channel_->method(kNv30SubchannelBlit, 0x0134, hw);
  if (s == Nv30Status::Ok) s = channel_->method(kNv30SubchannelBlit, 0x0100, z);
  if (s == Nv30Status::Ok) s = channel_->method(kNv30SubchannelBlit, 0x0130, z);
  if (s == Nv30Status::Ok) s = channel_->method(kNv30SubchannelSoftware, kNv30MethodPageFlip, hw);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  Flip& f = flips_[(flip_first_ + flip_count_) % kFlipQueue];
  f.head = head;
  f.start = start;
  f.sequence = ++flip_sequence_;
  f.written = false;
  ++flip_count_;
  channel_->kick();
  if (sequence) *sequence = f.sequence;
  return Nv30Status::Ok;
}

uint32_t Nv30Display::completed_flips(uint32_t head) const {
  return head < kMaxHeads ? __atomic_load_n(&completed_[head], __ATOMIC_ACQUIRE) : 0;
}

uint64_t Nv30Display::vblanks(uint32_t head) const { return head < kMaxHeads ? __atomic_load_n(&vblanks_[head], __ATOMIC_RELAXED) : 0; }

void Nv30Display::page_flips(uint32_t count) {
  if (count == 0) return;
  kernel::ScopedMutex guard(flip_lock_);
  driver::IRegisterSpace& r = setup_.vga->bar0();
  for (uint32_t i = 0; i < flip_count_ && count > 0; ++i) {
    Flip& f = flips_[(flip_first_ + i) % kFlipQueue];
    if (f.written) continue;
    r.write32(dispreg::kStart + f.head * dispreg::kHeadStride, f.start);   // latched at the head's next vblank (CONFIG = 2)
    f.written = true;
    --count;
  }
}

void Nv30Display::vblank(uint32_t head) {
  if (head >= kMaxHeads) [[unlikely]] return;
  __atomic_fetch_add(&vblanks_[head], 1, __ATOMIC_RELAXED);
  kernel::ScopedMutex guard(flip_lock_);
  // Written flips of this head complete; the queue keeps the others in order.
  uint32_t kept = 0;
  uint32_t done = 0;
  Flip keep[kFlipQueue];
  for (uint32_t i = 0; i < flip_count_; ++i) {
    const Flip& f = flips_[(flip_first_ + i) % kFlipQueue];
    if (f.head == head && f.written) {
      done = f.sequence;
      continue;
    }
    keep[kept++] = f;
  }
  if (done == 0) return;
  for (uint32_t i = 0; i < kept; ++i) flips_[i] = keep[i];
  flip_first_ = 0;
  flip_count_ = kept;
  __atomic_store_n(&completed_[head], done, __ATOMIC_RELEASE);
}

}  // namespace hardware::nv_nv30
