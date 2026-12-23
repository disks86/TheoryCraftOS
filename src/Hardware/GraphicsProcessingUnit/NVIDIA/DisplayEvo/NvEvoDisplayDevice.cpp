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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"
#include "Hardware/Monitor/Edid.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_evo {

namespace {

// Sizes offered besides the monitor's own timings when they fit the raster (the usual desktop sizes).
struct Size {
  uint32_t width, height;
};
constexpr Size kCommonSizes[] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1280, 1024}, {1366, 768}, {1440, 900},
                                 {1600, 900}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}, {3840, 2160}};
constexpr uint32_t kMaxSurfaceSide = 0x7fffu;   // the 15-bit size fields of the core surface and windows (9.1)

void copy_name(char (&out)[16], const char* stem, uint32_t number) {
  uint32_t n = 0;
  for (; stem[n] != 0 && n < 11; ++n) out[n] = stem[n];
  out[n++] = '-';
  char digits[4];
  uint32_t d = 0;
  do {
    digits[d++] = static_cast<char>('0' + number % 10u);
    number /= 10u;
  } while (number != 0 && d < 3);
  while (d != 0 && n < 15) out[n++] = digits[--d];
  out[n] = 0;
}

bool same_stem(const char* a, const char* b) {
  while (*a != 0 && *a == *b) ++a, ++b;
  return *a == *b;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// EDID over DDC and AUX

NvEvoDdcEdidSource::NvEvoDdcEdidSource(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                       const NvEvoChip& chip, const INvEvoBios& bios)
    : allocator_(allocator), bar0_(bar0), time_(time), chip_(chip), bios_(bios) {}

uint32_t NvEvoDdcEdidSource::read_edid(uint32_t dcb_index, const NvEvoDcbOutput& output, ByteView out) {
  (void)dcb_index;
  status_ = NvEvoStatus::Ok;
  if (output.i2c_index == 0xf) return 0;   // the entry has no bus
  NvEvoCcbEntry ccb;
  if (!bios_.ccb_entry(output.i2c_index, ccb)) [[unlikely]] {
    status_ = NvEvoStatus::NotFound;
    return 0;
  }
  NvEvoI2cPort port;
  if (const NvEvoStatus s = nv_evo_i2c_port(chip_, false, ccb, port); s != NvEvoStatus::Ok) [[unlikely]] {
    status_ = s;
    return 0;
  }
  ByteBuffer edid(allocator_);
  bool got = false;
  // DP reads its EDID over the AUX channel (12.11.2, I2C over AUX); the other outputs, and a DP entry whose port has no AUX, over the pins.
  if (output.type == dcb_type::kDp && port.aux != NvEvoCcbEntry::kNone) {
    NvEvoAux aux(bar0_, time_, chip_, port.aux, port.shared);
    got = i2c_edid::read(aux, &edid);
  } else if (port.pins != NvEvoI2cPins::None) {
    NvEvoI2cBus bus(bar0_, time_, chip_, port);
    if (const NvEvoStatus s = bus.init(); s != NvEvoStatus::Ok) [[unlikely]] {
      status_ = s;
      return 0;
    }
    got = i2c_edid::read(bus, &edid);
  }
  if (!got) return 0;   // nothing answered: no monitor (not an error)
  const uint64_t bytes = edid.size() < out.size() ? edid.size() : out.size();
  out.first(bytes).copy_from(edid.view().first(bytes));
  return static_cast<uint32_t>(bytes);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Helpers

ConnectorType nv_evo_connector_type(const NvEvoDcbOutput& o) {
  switch (o.type) {
    case dcb_type::kCrt: return ConnectorType::Vga;
    case dcb_type::kTv: return ConnectorType::Composite;
    case dcb_type::kTmds: return o.hdmi_allowed ? ConnectorType::Hdmi : ConnectorType::Dvi;
    case dcb_type::kLvds: return ConnectorType::Internal;
    case dcb_type::kDp: return ConnectorType::DisplayPort;
    default: return ConnectorType::Unknown;
  }
}

const char* nv_evo_connector_stem(const NvEvoDcbOutput& o) {
  switch (o.type) {
    case dcb_type::kCrt: return "VGA";
    case dcb_type::kTv: return "TV";
    case dcb_type::kTmds: return o.hdmi_allowed ? "HDMI" : "DVI";
    case dcb_type::kLvds: return "LVDS";
    case dcb_type::kDp: return "DP";
    default: return "Unknown";
  }
}

uint32_t nv_evo_framebuffer_pitch(uint32_t width) {
  if (width == 0 || width > kMaxSurfaceSide) [[unlikely]] return 0;
  return (width * 4u + kNvEvoSurfacePitchAlign - 1u) & ~(kNvEvoSurfacePitchAlign - 1u);
}

const char* nv_evo_display_error_name(NvEvoDisplayError e) {
  switch (e) {
    case NvEvoDisplayError::None: return "none";
    case NvEvoDisplayError::NoLitHead: return "no head is lit";
    case NvEvoDisplayError::NoMode: return "no such mode";
    case NvEvoDisplayError::NoMemory: return "the framebuffer memory is too small";
    case NvEvoDisplayError::BadLayout: return "the layout cannot be shown";
    case NvEvoDisplayError::CommitFailed: return "the commit failed";
    case NvEvoDisplayError::NoHead: return "no free head";
    case NvEvoDisplayError::OutputFailed: return "the output could not be lit";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The device

void NvEvoServiceTime::delay_us(uint64_t us) {
  base_.delay_us(us);
  if (engine_ == nullptr || in_service_) return;
  in_service_ = true;
  engine_->service();
  in_service_ = false;
}

NvEvoDisplayDevice::NvEvoDisplayDevice(driver::ITimeSource& time, const NvEvoChip& chip, const INvEvoOutputList& outputs,
                                       INvEvoEdidSource& edid, NvEvoPushBuffer& core, ArrayView<NvEvoPushBuffer* const> windows,
                                       ArrayView<uint32_t> sync, const NvEvoScanoutMemory& memory, const NvEvoBootState& boot, const char* name,
                                       INvEvoOutputEngine* engine)
    : time_(time), chip_(chip), outputs_(outputs), edid_(edid), core_(core), windows_(windows), sync_(sync), memory_(memory), boot_(boot),
      name_(name), engine_(engine), service_time_(time, engine) {}

void NvEvoDisplayDevice::find_connectors() {
  connector_count_ = 0;
  uint8_t seen[kNvEvoMaxConnectors] = {};
  const uint32_t outputs = outputs_.output_count();
  for (uint32_t i = 0; i < outputs && i < 32; ++i) {
    NvEvoDcbOutput o;
    if (!outputs_.output(i, o) || o.type == dcb_type::kUnused) continue;
    uint32_t c = 0;
    while (c < connector_count_ && seen[c] != o.connector) ++c;
    if (c == connector_count_) {
      if (connector_count_ >= kNvEvoMaxConnectors) [[unlikely]] continue;
      seen[c] = o.connector;
      Connector& n = connectors_[connector_count_++];
      n = Connector{};
      n.type = nv_evo_connector_type(o);
      n.dcb_index = static_cast<uint8_t>(i);
      n.output = o;
      if (o.type == dcb_type::kCrt) n.crt_index = static_cast<uint8_t>(i), n.crt_output = o;
    }
    Connector& n = connectors_[c];
    n.dcb_mask |= 1u << i;
    // The EDID is read through the first entry with a bus; a digital entry names the connector (DVI-I: the TMDS entry) and is the one a
    // mode set lights.
    if (n.output.i2c_index == 0xf && o.i2c_index != 0xf) n.dcb_index = static_cast<uint8_t>(i), n.output.i2c_index = o.i2c_index;
    if (o.type == dcb_type::kCrt && n.crt_index == 0xff) n.crt_index = static_cast<uint8_t>(i), n.crt_output = o;
    if (n.output.type == dcb_type::kCrt && o.type != dcb_type::kCrt) {
      const uint8_t bus = n.output.i2c_index;
      n.output = o;
      n.dcb_index = static_cast<uint8_t>(i);
      if (o.i2c_index == 0xf) n.output.i2c_index = bus;
      n.type = nv_evo_connector_type(o);
    }
  }
  // Names once the connectors are complete (a DVI-I connector is named by its TMDS entry): the stem and a number per stem from 1.
  for (uint32_t c = 0; c < connector_count_; ++c) {
    uint32_t number = 1;
    for (uint32_t k = 0; k < c; ++k) number += same_stem(nv_evo_connector_stem(connectors_[k].output), nv_evo_connector_stem(connectors_[c].output));
    copy_name(connectors_[c].name, nv_evo_connector_stem(connectors_[c].output), number);
  }
  // The lit heads: the connector holding the DCB entry the head's OR matched; the head keeps the VBIOS's raster and OR.
  for (Head& h : heads_) h = Head{};
  for (uint32_t i = 0; i < boot_.count; ++i) {
    const NvEvoBootHead& b = boot_.heads[i];
    if (b.head >= kNvEvoMaxBootHeads || !b.output.has_output) continue;
    Head& h = heads_[b.head];
    for (uint32_t c = 0; c < connector_count_; ++c) {
      if ((connectors_[c].dcb_mask >> b.output.dcb_index & 1u) && connectors_[c].head == ~0u) {
        connectors_[c].head = b.head;
        h.connector = c;
        break;
      }
    }
    if (h.connector == ~0u) continue;
    h.active = true;
    h.from_boot = true;
    h.mode = b.mode;
    h.refresh_millihz = b.refresh_millihz;
    h.config.head = b.head;
    h.config.dcb_index = b.output.dcb_index;
    h.config.output = b.output.output;
    h.config.mode = b.mode;
    (void)nv_evo_route_from_boot(chip_, b, h.route);   // (has_output implies found)
  }
}

bool NvEvoDisplayDevice::detect(uint32_t c) {
  Connector& n = connectors_[c];
  uint8_t edid[kNvEvoEdidBytes];
  const uint32_t bytes = edid_.read_edid(n.dcb_index, n.output, ByteView(edid, sizeof(edid)));
  const bool connected = bytes != 0 || n.head != ~0u;
  const bool changed = connected != n.connected || bytes != n.edid_bytes ||
                       !ConstByteView(edid, bytes).equals(ConstByteView(n.edid, n.edid_bytes));
  n.connected = connected;
  n.edid_bytes = bytes;
  ByteView(n.edid, sizeof(n.edid)).first(bytes).copy_from(ConstByteView(edid, bytes));
  // What the EDID says for a mode set: its full timings, bits per colour, HDMI, audio and the ELD.
  const ConstByteView view(n.edid, n.edid_bytes);
  n.timing_count = nv_evo_edid_timings(view, ArrayView<NvEvoTiming>(n.timings, kNvEvoConnectorTimings));
  n.bpc = 8;
  n.hdmi = n.audio = n.analog = false;
  n.eld_bytes = 0;
  EdidInfo info;
  if (n.edid_bytes != 0 && parse_edid(view, &info)) {
    n.bpc = info.bits_per_color >= 6 ? info.bits_per_color : 8u;
    n.hdmi = info.hdmi;
    n.audio = info.has_audio;
    n.analog = !info.digital;
    if (n.audio) n.eld_bytes = nv_evo_eld_from_edid(view, n.output.type == dcb_type::kDp, ByteView(n.eld, sizeof(n.eld)));
  }
  return changed;
}

const NvEvoDisplayDevice::Head* NvEvoDisplayDevice::head_of(uint32_t c) const {
  if (c >= connector_count_ || connectors_[c].head >= kNvEvoMaxBootHeads) return nullptr;
  const Head& h = heads_[connectors_[c].head];
  return h.active ? &h : nullptr;
}

uint32_t NvEvoDisplayDevice::head_connector(uint32_t head) const {
  return head < kNvEvoMaxBootHeads && heads_[head].active ? heads_[head].connector : ~0u;
}

bool NvEvoDisplayDevice::head_mode(uint32_t head, NvEvoMode& out) const {
  if (head >= kNvEvoMaxBootHeads || !heads_[head].active) return false;
  out = heads_[head].mode;
  return true;
}

bool NvEvoDisplayDevice::head_route(uint32_t head, NvEvoOutputRoute& out) const {
  if (head >= kNvEvoMaxBootHeads || !heads_[head].active) return false;
  out = heads_[head].route;
  return true;
}

bool NvEvoDisplayDevice::fits(const NvEvoMode& m, uint32_t width, uint32_t height) {
  return width != 0 && height != 0 && width <= m.hdisplay && height <= m.vdisplay && nv_evo_framebuffer_pitch(width) != 0;
}

uint32_t NvEvoDisplayDevice::active_heads() const {
  uint32_t mask = 0;
  for (uint32_t h = 0; h < kNvEvoMaxBootHeads; ++h) mask |= uint32_t{heads_[h].active} << h;
  return mask;
}

uint32_t NvEvoDisplayDevice::sors_in_use(uint32_t except_head) const {
  uint32_t mask = 0;
  for (uint32_t h = 0; h < kNvEvoMaxBootHeads; ++h) {
    if (h == except_head) continue;
    const Head* sources[2] = {&heads_[h], &pending_[h]};
    for (const Head* s : sources) {
      if (s->active && s->route.valid && s->route.type == NvEvoOrType::Sor && s->route.index < 32) mask |= 1u << s->route.index;
    }
  }
  return mask;
}

bool NvEvoDisplayDevice::choose_raster(uint32_t c, uint32_t width, uint32_t height, NvEvoMode& out) const {
  if (c >= connector_count_ || width == 0 || height == 0 || nv_evo_framebuffer_pitch(width) == 0) return false;
  const Connector& n = connectors_[c];
  const Head* cur = head_of(c);
  if (engine_ != nullptr) {
    // A timing of exactly the size: the preferred one, then the refresh the head runs, then the highest refresh.
    int32_t best = -1;
    uint32_t best_rank = 0;
    for (uint32_t i = 0; i < n.timing_count; ++i) {
      const NvEvoTiming& t = n.timings[i];
      if (t.mode.hdisplay != width || t.mode.vdisplay != height) continue;
      const uint32_t rank = t.preferred ? 3u : (cur != nullptr && t.refresh_millihz == cur->refresh_millihz ? 2u : 1u);
      if (best < 0 || rank > best_rank || (rank == best_rank && t.refresh_millihz > n.timings[best].refresh_millihz)) {
        best = static_cast<int32_t>(i);
        best_rank = rank;
      }
    }
    if (best >= 0) {
      out = n.timings[best].mode;
      return true;
    }
  }
  if (cur != nullptr && fits(cur->mode, width, height)) {
    out = cur->mode;
    return true;
  }
  if (engine_ == nullptr) return false;
  // Scaled on a timing that holds the picture: the preferred one, else the largest.
  int32_t best = -1;
  for (uint32_t i = 0; i < n.timing_count; ++i) {
    const NvEvoTiming& t = n.timings[i];
    if (!fits(t.mode, width, height)) continue;
    if (t.preferred) {
      best = static_cast<int32_t>(i);
      break;
    }
    if (best < 0 || uint64_t{t.mode.hdisplay} * t.mode.vdisplay > uint64_t{n.timings[best].mode.hdisplay} * n.timings[best].mode.vdisplay) {
      best = static_cast<int32_t>(i);
    }
  }
  if (best < 0) return false;
  out = n.timings[best].mode;
  return true;
}

void NvEvoDisplayDevice::build_modes() {
  mode_count_ = 0;
  if (primary_ >= connector_count_) return;
  const Head* h = head_of(primary_);
  if (h == nullptr && engine_ == nullptr) return;
  const auto add = [this](uint32_t w, uint32_t ht) {
    NvEvoMode m;
    if (mode_count_ >= kNvEvoMaxDeviceModes || !choose_raster(primary_, w, ht, m)) return;
    for (uint32_t i = 0; i < mode_count_; ++i) {
      if (modes_[i].width == w && modes_[i].height == ht) return;
    }
    modes_[mode_count_++] = DisplayMode{w, ht};
  };
  if (h != nullptr) add(h->mode.hdisplay, h->mode.vdisplay);   // the raster's own size first: shown 1:1
  const Connector& n = connectors_[primary_];
  for (uint32_t i = 0; i < n.timing_count; ++i) add(n.timings[i].mode.hdisplay, n.timings[i].mode.vdisplay);
  EdidInfo info;
  if (n.edid_bytes != 0 && parse_edid(ConstByteView(n.edid, n.edid_bytes), &info)) {
    for (uint32_t i = 0; i < info.timing_count; ++i) {
      if (!info.timings[i].interlaced) add(info.timings[i].width, info.timings[i].height);
    }
  }
  for (const Size& s : kCommonSizes) add(s.width, s.height);
}

bool NvEvoDisplayDevice::initialize() {
  kernel::ScopedMutex lock(mutex_);
  find_connectors();
  for (uint32_t c = 0; c < connector_count_; ++c) detect(c);
  primary_ = ~0u;
  for (uint32_t c = 0; c < connector_count_ && primary_ == ~0u; ++c) {
    if (head_of(c) != nullptr) primary_ = c;
  }
  if (primary_ == ~0u) {
    // Nothing lit: with an engine, the first monitor with a timing is lit at its preferred one.
    for (uint32_t c = 0; c < connector_count_ && engine_ != nullptr && primary_ == ~0u; ++c) {
      if (connectors_[c].connected && connectors_[c].timing_count != 0) primary_ = c;
    }
    if (primary_ == ~0u) [[unlikely]] {
      primary_ = 0;
      return fail(NvEvoDisplayError::NoLitHead);
    }
    const Connector& n = connectors_[primary_];
    uint32_t pick = 0;
    for (uint32_t i = 0; i < n.timing_count; ++i) {
      if (n.timings[i].preferred) {
        pick = i;
        break;
      }
    }
    Target t;
    t.connector = primary_;
    t.width = n.timings[pick].mode.hdisplay;
    t.height = n.timings[pick].mode.vdisplay;
    t.mode = n.timings[pick].mode;
    current_ = 0;
    if (!apply(&t, 1, t.width, t.height, false)) return false;
    build_modes();
    return true;
  }
  build_modes();
  // Every lit head shows the whole picture (a clone, as the VBIOS left it) at the primary monitor's raster size, scaled up to its own. A
  // head whose raster is smaller than the picture keeps what the VBIOS shows (the scaler is not asked to shrink).
  const Head* p = head_of(primary_);
  const uint32_t w = p->mode.hdisplay, ht = p->mode.vdisplay;
  Target targets[kNvEvoMaxBootHeads];
  uint32_t count = 0;
  for (const Head& h : heads_) {
    if (h.active && fits(h.mode, w, ht)) targets[count++] = Target{h.connector, 0, 0, w, ht, h.mode, false, ~0u};
  }
  current_ = 0;
  return apply(targets, count, w, ht, false);
}

bool NvEvoDisplayDevice::mode_info(uint32_t index, DisplayMode* out) const {
  if (index >= mode_count_ || out == nullptr) return false;
  *out = modes_[index];
  return true;
}

bool NvEvoDisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex lock(mutex_);
  if (index >= mode_count_) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  const DisplayMode m = modes_[index];
  Target targets[kNvEvoMaxBootHeads];
  uint32_t count = 0;
  if (engine_ != nullptr) {
    // The primary monitor at the raster the size needs; the other monitors that showed the picture clone it where their raster holds
    // it, the rest go off.
    NvEvoMode mode;
    if (!choose_raster(primary_, m.width, m.height, mode)) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
    targets[count++] = Target{primary_, 0, 0, m.width, m.height, mode, false, ~0u};
  }
  for (uint32_t i = 0; i < shown_count_; ++i) {
    const Head& h = heads_[shown_[i].head];
    if (!h.active || (engine_ != nullptr && h.connector == primary_)) continue;
    if (fits(h.mode, m.width, m.height)) targets[count++] = Target{h.connector, 0, 0, m.width, m.height, h.mode, false, ~0u};
  }
  if (count == 0) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  if (!apply(targets, count, m.width, m.height, engine_ != nullptr)) return false;
  current_ = index;
  return true;
}

void NvEvoDisplayDevice::release_head(uint32_t head) {
  Head& h = heads_[head];
  if (engine_ != nullptr && h.route.valid) {
    h.config.eld = ConstByteView();
    if (const NvEvoStatus s = engine_->release(h.config, h.route); s != NvEvoStatus::Ok) [[unlikely]] status_ = s;
  }
  if (h.connector < connector_count_ && connectors_[h.connector].head == head) connectors_[h.connector].head = ~0u;
  h = Head{};
}

bool NvEvoDisplayDevice::apply(Target* targets, uint32_t count, uint32_t fb_width, uint32_t fb_height, bool others_off) {
  // 1. What is asked must fit the memory and the rasters; nothing is touched before that is known.
  const uint32_t pitch = nv_evo_framebuffer_pitch(fb_width);
  if (pitch == 0 || fb_height == 0 || fb_height > kMaxSurfaceSide || count > kNvEvoMaxBootHeads) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  if (uint64_t{pitch} * fb_height > memory_.cpu.size()) [[unlikely]] return fail(NvEvoDisplayError::NoMemory);
  // 2. The head of each monitor: the one driving it, else a free one the output may use.
  uint32_t used = 0;
  for (uint32_t i = 0; i < count; ++i) {
    Target& t = targets[i];
    if (t.connector >= connector_count_ || !fits(t.mode, t.width, t.height) || t.x > fb_width || t.width > fb_width - t.x || t.y > fb_height ||
        t.height > fb_height - t.y) [[unlikely]] {
      return fail(NvEvoDisplayError::BadLayout);
    }
    const Head* h = head_of(t.connector);
    t.head = h != nullptr ? connectors_[t.connector].head : ~0u;
    t.modeset = h == nullptr || !nv_evo_same_timing(h->mode, t.mode);
    if (t.modeset && engine_ == nullptr) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
    if (t.head != ~0u) used |= 1u << t.head;
  }
  const uint32_t staying = others_off && engine_ != nullptr ? 0u : active_heads();
  for (uint32_t i = 0; i < count; ++i) {
    Target& t = targets[i];
    if (t.head != ~0u) continue;
    const NvEvoDcbOutput& o = connectors_[t.connector].output;
    uint32_t free = engine_->head_mask() & o.heads & ~used & ~staying & ((1u << kNvEvoMaxBootHeads) - 1u);
    if (o.location != 0) free &= 0x3u;   // a PIOR only on heads 0 and 1 (12.4.2)
    if (free == 0) [[unlikely]] return fail(NvEvoDisplayError::NoHead);
    t.head = static_cast<uint32_t>(__builtin_ctz(free));
    used |= 1u << t.head;
  }
  // 3. The heads that go off or change their raster are detached first (10.3 steps 1 to 3) and their outputs released.
  uint32_t attach = 0, detach = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (!targets[i].modeset) continue;
    attach |= 1u << targets[i].head;
    if (heads_[targets[i].head].active) detach |= 1u << targets[i].head;
  }
  if (others_off && engine_ != nullptr) detach |= active_heads() & ~used;
  if (detach != 0) {
    if (const NvEvoStatus s = commit(nullptr, 0, 0, 0, 0, 0, detach); s != NvEvoStatus::Ok) [[unlikely]] {
      return fail(NvEvoDisplayError::CommitFailed, s);
    }
    for (uint32_t d = detach; d != 0; d &= d - 1) release_head(static_cast<uint32_t>(__builtin_ctz(d)));
    // Shown entries of released heads are gone with them.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < shown_count_; ++i) {
      if (heads_[shown_[i].head].active) shown_[kept++] = shown_[i];
    }
    shown_count_ = kept;
  }
  // 4. Each output of a mode set prepared (OR, power, link, HDMI).
  for (Head& p : pending_) p = Head{};
  for (uint32_t i = 0; i < count; ++i) {
    const Target& t = targets[i];
    if (!t.modeset) continue;
    Connector& n = connectors_[t.connector];
    Head& p = pending_[t.head];
    const bool crt = n.analog && n.crt_index != 0xff;   // DVI-I with an analog monitor: the DAC entry
    p.config.head = t.head;
    p.config.dcb_index = crt ? n.crt_index : n.dcb_index;
    p.config.output = crt ? n.crt_output : n.output;
    p.config.mode = t.mode;
    p.config.sink_max_bpc = n.bpc;
    p.config.hdmi_sink = n.hdmi;
    p.config.audio = n.audio;
    p.config.eld = ConstByteView(n.eld, n.eld_bytes);
    p.config.sors_in_use = sors_in_use(t.head);
    if (const NvEvoStatus s = engine_->prepare(p.config, p.route); s != NvEvoStatus::Ok) [[unlikely]] {
      for (uint32_t k = 0; k < i; ++k) {
        Head& q = pending_[targets[k].head];
        if (targets[k].modeset && q.route.valid) (void)engine_->release(q.config, q.route);
        q = Head{};
      }
      p = Head{};
      return fail(NvEvoDisplayError::OutputFailed, s);
    }
    p.active = true;
    p.connector = t.connector;
    p.mode = t.mode;
    p.refresh_millihz = nv_evo_mode_refresh_millihz(t.mode);
  }
  // 5. The commit: the picture cleared before it is shown, then the ORs attached, the heads programmed and the planes shown.
  Shown shown[kNvEvoMaxBootHeads];
  for (uint32_t i = 0; i < count; ++i) shown[i] = Shown{targets[i].head, targets[i].x, targets[i].y, targets[i].width, targets[i].height};
  ByteView picture = memory_.cpu.first(uint64_t{pitch} * fb_height);
  picture.fill(0);
  if (const NvEvoStatus s = commit(shown, count, fb_width, fb_height, pitch, attach, 0); s != NvEvoStatus::Ok) [[unlikely]] {
    for (uint32_t a = attach; a != 0; a &= a - 1) {
      Head& p = pending_[__builtin_ctz(a)];
      if (p.route.valid) (void)engine_->release(p.config, p.route);
      p = Head{};
    }
    return fail(NvEvoDisplayError::CommitFailed, s);
  }
  // 6. The new heads recorded; audio and backlight follow the picture (their failure does not take it away: last_status()).
  NvEvoStatus after = NvEvoStatus::Ok;
  for (uint32_t a = attach; a != 0; a &= a - 1) {
    const uint32_t h = static_cast<uint32_t>(__builtin_ctz(a));
    Head& p = pending_[h];
    if (const NvEvoStatus s = engine_->finish(p.config, p.route); s != NvEvoStatus::Ok && after == NvEvoStatus::Ok) [[unlikely]] after = s;
    p.config.eld = ConstByteView();
    heads_[h] = p;
    p = Head{};
    connectors_[heads_[h].connector].head = h;
    connectors_[heads_[h].connector].connected = true;
  }
  status_ = after;
  error_ = NvEvoDisplayError::None;
  taken_over_ = true;
  for (uint32_t i = 0; i < count; ++i) shown_[i] = shown[i];
  shown_count_ = count;
  set_framebuffer(picture, fb_width, fb_height, pitch, true);   // A8R8G8B8: B, G, R, A in memory
  mark_all_dirty();
  return true;
}

NvEvoStatus NvEvoDisplayDevice::commit(const Shown* shown, uint32_t count, uint32_t fb_width, uint32_t fb_height, uint32_t pitch, uint32_t attach,
                                       uint32_t detach) {
  const bool nvd = chip_.family == NvEvoFamily::NvDisplay;
  // Without an engine the host has no route to an OR under GSP-RM (its boot state and outputs are RM's, 3.3).
  if (engine_ == nullptr && chip_.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::GspOwned;
  if (chip_.family != NvEvoFamily::Evo1 && chip_.family != NvEvoFamily::Evo2 && !nvd) [[unlikely]] return NvEvoStatus::Unsupported;
  NvEvoMethodList& core = core_list_;
  core.clear();
  NvEvoCommitPlane planes[kNvEvoMaxBootHeads];
  uint32_t plane_count = 0;
  NvEvoCoreInterlock interlock;
  // The first commit restates what the VBIOS armed on every lit head (12.3.6) that this commit does not change: the UPDATE makes the
  // core's assembly state the armed one, and a head left out would lose its OR.
  if (!restated_) {
    for (uint32_t i = 0; i < boot_.count; ++i) {
      if ((attach | detach) >> boot_.heads[i].head & 1u) continue;
      if (const NvEvoStatus st = nv_evo_takeover_methods(chip_, boot_.heads[i], core); st != NvEvoStatus::Ok) [[unlikely]] return st;
    }
  }
  // 10.3 steps 1 and 2: the heads going off lose their planes and their OR.
  for (uint32_t d = detach; d != 0; d &= d - 1) {
    const uint32_t h = static_cast<uint32_t>(__builtin_ctz(d));
    if (const NvEvoStatus st = nv_evo_detach_methods(chip_, h, heads_[h].route, core); st != NvEvoStatus::Ok) [[unlikely]] return st;
    const uint32_t window = h * 2u;
    if (!nvd || window >= windows_.size() || windows_[window] == nullptr) continue;
    if (plane_count >= kNvEvoMaxBootHeads) [[unlikely]] return NvEvoStatus::NoSpace;
    NvEvoMethodList& list = window_lists_[plane_count];
    list.clear();
    NvEvoWindowFlip off;
    off.enable = false;
    if (const NvEvoStatus st = nv_evo_window_flip(chip_, off, list); st != NvEvoStatus::Ok) [[unlikely]] return st;
    if (const NvEvoStatus st = nv_evo_window_update(chip_, true, 0, 0, false, list); st != NvEvoStatus::Ok) [[unlikely]] return st;
    planes[plane_count++] = NvEvoCommitPlane{windows_[window], &list, false, 0};
    interlock.windows |= 1u << window;
  }
  // Steps 4 and 5: the ORs of the heads being set attached, their rasters programmed.
  for (uint32_t a = attach; a != 0; a &= a - 1) {
    const uint32_t h = static_cast<uint32_t>(__builtin_ctz(a));
    if (const NvEvoStatus st = nv_evo_attach_methods(chip_, h, pending_[h].route, pending_[h].mode, core); st != NvEvoStatus::Ok) [[unlikely]] return st;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const Shown& s = shown[i];
    if (s.head >= kNvEvoMaxBootHeads) [[unlikely]] return NvEvoStatus::BadArgument;
    const Head& head = (attach >> s.head & 1u) ? pending_[s.head] : heads_[s.head];
    if (!head.active || s.width == 0 || s.height == 0 || s.x > fb_width || s.width > fb_width - s.x || s.y > fb_height ||
        s.height > fb_height - s.y) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
    NvEvoViewportRequest vq;
    vq.input_width = s.width;
    vq.input_height = s.height;
    vq.mode_width = head.mode.hdisplay;
    vq.mode_height = head.mode.vdisplay;
    vq.scaling = NvEvoScaling::Aspect;
    NvEvoViewport vp;
    if (const NvEvoStatus st = nv_evo_viewport(vq, vp); st != NvEvoStatus::Ok) [[unlikely]] return st;
    if (const NvEvoStatus st = nv_evo_head_view(chip_, s.head, vp, core); st != NvEvoStatus::Ok) [[unlikely]] return st;
    if (!nvd) {
      NvEvoCoreSurface cs;
      cs.enable = true;
      cs.ctxdma = memory_.image.ctxdma;
      cs.offset = memory_.image.offset;
      cs.width = fb_width;
      cs.height = fb_height;
      cs.pitch = pitch;
      cs.x = s.x;
      cs.y = s.y;
      if (const NvEvoStatus st = nv_evo_head_core_surface(chip_, s.head, cs, core); st != NvEvoStatus::Ok) [[unlikely]] return st;
      continue;
    }
    // NVDisplay: window 2h of head h (7.5 step 6), owned by the head, scaled by the head (upscaling allowed in its usage bounds).
    const uint32_t window = s.head * 2u;
    if (window >= windows_.size() || windows_[window] == nullptr || plane_count >= kNvEvoMaxBootHeads) [[unlikely]] return NvEvoStatus::BadArgument;
    NvEvoHeadUsage usage;
    if (const NvEvoStatus st = nv_evo_head_usage_bounds(chip_, s.head, usage, core); st != NvEvoStatus::Ok) [[unlikely]] return st;
    if (const NvEvoStatus st = nv_evo_window_owner(chip_, window, s.head, core); st != NvEvoStatus::Ok) [[unlikely]] return st;
    NvEvoWindowFlip flip;
    flip.surface.image = memory_.image;
    flip.surface.width = fb_width;
    flip.surface.height = fb_height;
    flip.surface.pitch = pitch;
    flip.src_x = s.x;
    flip.src_y = s.y;
    flip.src_width = s.width;
    flip.src_height = s.height;
    NvEvoMethodList& list = window_lists_[plane_count];
    list.clear();
    if (const NvEvoStatus st = nv_evo_window_flip(chip_, flip, list); st != NvEvoStatus::Ok) [[unlikely]] return st;
    if (const NvEvoStatus st = nv_evo_window_update(chip_, true, 0, 0, false, list); st != NvEvoStatus::Ok) [[unlikely]] return st;
    planes[plane_count] = NvEvoCommitPlane{windows_[window], &list, false, 0};
    ++plane_count;
    interlock.windows |= 1u << window;
  }
  if (const NvEvoStatus st = nv_evo_core_update(chip_, interlock, true, kNvEvoCoreNotifierOffset, core); st != NvEvoStatus::Ok) [[unlikely]] {
    return st;
  }
  NvEvoCommit c;
  c.core = &core;
  c.planes = ArrayView<const NvEvoCommitPlane>(planes, plane_count);
  // A mode set starts the supervisor: its stages run while the commit waits (the engine's service()).
  driver::ITimeSource& wait = engine_ != nullptr ? static_cast<driver::ITimeSource&>(service_time_) : time_;
  const NvEvoStatus st = nv_evo_commit(chip_, core_, c, sync_, wait);
  if (st == NvEvoStatus::Ok) restated_ = true;
  return st;
}

bool NvEvoDisplayDevice::connector_info(uint32_t c, ConnectorInfo* out) const {
  if (c >= connector_count_ || out == nullptr) return false;
  const Connector& n = connectors_[c];
  *out = ConnectorInfo{};
  out->connected = n.connected;
  out->type = n.type;
  for (uint32_t i = 0; i < sizeof(out->name) && n.name[i] != 0; ++i) out->name[i] = n.name[i];
  if (const Head* h = head_of(c)) {
    out->preferred_width = h->mode.hdisplay;
    out->preferred_height = h->mode.vdisplay;
  } else if (engine_ != nullptr) {
    for (uint32_t i = 0; i < n.timing_count; ++i) {
      if (!n.timings[i].preferred) continue;
      out->preferred_width = n.timings[i].mode.hdisplay;
      out->preferred_height = n.timings[i].mode.vdisplay;
    }
  }
  return true;
}

uint32_t NvEvoDisplayDevice::read_edid(uint32_t c, ByteView out) {
  kernel::ScopedMutex lock(mutex_);
  if (c >= connector_count_) return 0;
  const Connector& n = connectors_[c];
  const uint64_t bytes = n.edid_bytes < out.size() ? n.edid_bytes : out.size();
  out.first(bytes).copy_from(ConstByteView(n.edid, bytes));
  return static_cast<uint32_t>(bytes);
}

bool NvEvoDisplayDevice::refresh_connectors() {
  kernel::ScopedMutex lock(mutex_);
  bool changed = false;
  for (uint32_t c = 0; c < connector_count_; ++c) changed |= detect(c);
  if (changed) {
    const uint32_t shown_width = width(), shown_height = height();
    build_modes();
    for (uint32_t i = 0; i < mode_count_; ++i) {
      if (modes_[i].width == shown_width && modes_[i].height == shown_height) current_ = i;
    }
  }
  return changed;
}

bool NvEvoDisplayDevice::mode_available(uint32_t c, uint32_t width, uint32_t height) const {
  NvEvoMode m;
  return choose_raster(c, width, height, m);
}

uint32_t NvEvoDisplayDevice::device_modes(uint32_t c, MonitorMode* out, uint32_t capacity) const {
  if (c >= connector_count_ || out == nullptr || capacity == 0) return 0;
  const Head* h = head_of(c);
  const Connector& n = connectors_[c];
  uint32_t count = 0;
  bool listed = false;   // the head's raster is one of the timings
  if (engine_ != nullptr) {
    for (uint32_t i = 0; i < n.timing_count && count < capacity; ++i) {
      const NvEvoTiming& t = n.timings[i];
      listed |= h != nullptr && nv_evo_same_timing(t.mode, h->mode);
      out[count++] = MonitorMode{t.mode.hdisplay, t.mode.vdisplay, t.refresh_millihz, false, t.preferred};
    }
  }
  if (h != nullptr && !listed && count < capacity) {
    out[count++] = MonitorMode{h->mode.hdisplay, h->mode.vdisplay, h->refresh_millihz, false, n.timing_count == 0 || engine_ == nullptr};
  }
  return count;
}

bool NvEvoDisplayDevice::can_set_refresh(uint32_t c) const {
  const Head* h = head_of(c);
  if (engine_ == nullptr || h == nullptr) return false;
  const Connector& n = connectors_[c];
  for (uint32_t i = 0; i < n.timing_count; ++i) {
    const NvEvoMode& m = n.timings[i].mode;
    if (m.hdisplay == h->mode.hdisplay && m.vdisplay == h->mode.vdisplay && !nv_evo_same_timing(m, h->mode)) return true;
  }
  return false;
}

bool NvEvoDisplayDevice::set_refresh(uint32_t c, uint32_t refresh_millihz) {
  kernel::ScopedMutex lock(mutex_);
  const Head* h = head_of(c);
  if (engine_ == nullptr || h == nullptr || refresh_millihz == 0) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  // The timing of the same size whose refresh is nearest, within half a percent.
  const Connector& n = connectors_[c];
  int32_t best = -1;
  uint32_t best_diff = 0;
  for (uint32_t i = 0; i < n.timing_count; ++i) {
    const NvEvoTiming& t = n.timings[i];
    if (t.mode.hdisplay != h->mode.hdisplay || t.mode.vdisplay != h->mode.vdisplay) continue;
    const uint32_t diff = t.refresh_millihz > refresh_millihz ? t.refresh_millihz - refresh_millihz : refresh_millihz - t.refresh_millihz;
    if (diff * 200u > refresh_millihz) continue;
    if (best < 0 || diff < best_diff) best = static_cast<int32_t>(i), best_diff = diff;
  }
  if (best < 0) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  // Everything shown stays where it is; only this monitor's raster changes.
  Target targets[kNvEvoMaxBootHeads];
  uint32_t count = 0;
  for (uint32_t i = 0; i < shown_count_; ++i) {
    const Shown& s = shown_[i];
    const Head& sh = heads_[s.head];
    if (!sh.active) continue;
    const NvEvoMode& mode = sh.connector == c ? n.timings[best].mode : sh.mode;
    targets[count++] = Target{sh.connector, s.x, s.y, s.width, s.height, mode, false, ~0u};
  }
  return apply(targets, count, width(), height(), false);
}

bool NvEvoDisplayDevice::set_display_mode(uint32_t c, uint32_t width, uint32_t height) {
  kernel::ScopedMutex lock(mutex_);
  NvEvoMode mode;
  if (!choose_raster(c, width, height, mode)) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  Target t{c, 0, 0, width, height, mode, false, ~0u};
  // With an engine the device shows this one monitor (the others go off) and it becomes the primary one.
  if (!apply(&t, 1, width, height, engine_ != nullptr)) return false;
  if (engine_ != nullptr && c != primary_) {
    primary_ = c;
    build_modes();
  }
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (c == primary_ && modes_[i].width == width && modes_[i].height == height) current_ = i;
  }
  return true;
}

bool NvEvoDisplayDevice::supports_multiple_displays() const {
  if (engine_ != nullptr) return __builtin_popcount(engine_->head_mask()) > 1 && connector_count_ > 1;
  return boot_.count > 1;
}

bool NvEvoDisplayDevice::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) {
  kernel::ScopedMutex lock(mutex_);
  if (placements == nullptr || count == 0 || count > kNvEvoMaxBootHeads) [[unlikely]] return fail(NvEvoDisplayError::BadLayout);
  Target targets[kNvEvoMaxBootHeads];
  for (uint32_t i = 0; i < count; ++i) {
    const ScanoutPlacement& p = placements[i];
    NvEvoMode mode;
    if (!choose_raster(p.connector, p.width, p.height, mode) || p.x > desktop_width || p.width > desktop_width - p.x || p.y > desktop_height ||
        p.height > desktop_height - p.y) [[unlikely]] {
      return fail(NvEvoDisplayError::BadLayout);
    }
    for (uint32_t k = 0; k < i; ++k) {
      if (placements[k].connector == p.connector) [[unlikely]] return fail(NvEvoDisplayError::BadLayout);
    }
    targets[i] = Target{p.connector, p.x, p.y, p.width, p.height, mode, false, ~0u};
  }
  // With an engine a connector left out of the layout goes off (IMonitorSource: "connectors not listed show nothing").
  if (!apply(targets, count, desktop_width, desktop_height, engine_ != nullptr)) return false;
  if (engine_ != nullptr && head_of(primary_) == nullptr) {
    primary_ = placements[0].connector;
    build_modes();
  }
  return true;
}

}  // namespace hardware::nv_evo
