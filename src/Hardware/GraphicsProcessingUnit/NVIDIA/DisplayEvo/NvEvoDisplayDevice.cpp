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
    case NvEvoDisplayError::NoLitHead: return "the VBIOS lit no head";
    case NvEvoDisplayError::NoMode: return "no such mode";
    case NvEvoDisplayError::NoMemory: return "the framebuffer memory is too small";
    case NvEvoDisplayError::BadLayout: return "the layout cannot be shown";
    case NvEvoDisplayError::CommitFailed: return "the commit failed";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The device

NvEvoDisplayDevice::NvEvoDisplayDevice(driver::ITimeSource& time, const NvEvoChip& chip, const INvEvoOutputList& outputs,
                                       INvEvoEdidSource& edid, NvEvoPushBuffer& core, ArrayView<NvEvoPushBuffer* const> windows,
                                       ArrayView<uint32_t> sync, const NvEvoScanoutMemory& memory, const NvEvoBootState& boot, const char* name)
    : time_(time), chip_(chip), outputs_(outputs), edid_(edid), core_(core), windows_(windows), sync_(sync), memory_(memory), boot_(boot),
      name_(name) {}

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
    }
    Connector& n = connectors_[c];
    n.dcb_mask |= 1u << i;
    // The EDID is read through the first entry with a bus; a digital entry names the connector (DVI-I: the TMDS entry).
    if (n.output.i2c_index == 0xf && o.i2c_index != 0xf) n.dcb_index = static_cast<uint8_t>(i), n.output.i2c_index = o.i2c_index;
    if (n.output.type == dcb_type::kCrt && o.type != dcb_type::kCrt) {
      const uint8_t bus = n.output.i2c_index;
      n.output = o;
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
  // The lit heads: the connector holding the DCB entry the head's OR matched.
  for (uint32_t i = 0; i < boot_.count; ++i) {
    const NvEvoBootHead& b = boot_.heads[i];
    if (!b.output.has_output) continue;
    for (uint32_t c = 0; c < connector_count_; ++c) {
      if ((connectors_[c].dcb_mask >> b.output.dcb_index & 1u) && connectors_[c].lit_head == ~0u) connectors_[c].lit_head = b.head;
    }
  }
}

bool NvEvoDisplayDevice::detect(uint32_t c) {
  Connector& n = connectors_[c];
  uint8_t edid[kNvEvoEdidBytes];
  const uint32_t bytes = edid_.read_edid(n.dcb_index, n.output, ByteView(edid, sizeof(edid)));
  const bool connected = bytes != 0 || n.lit_head != ~0u;
  const bool changed = connected != n.connected || bytes != n.edid_bytes ||
                       !ConstByteView(edid, bytes).equals(ConstByteView(n.edid, n.edid_bytes));
  n.connected = connected;
  n.edid_bytes = bytes;
  ByteView(n.edid, sizeof(n.edid)).first(bytes).copy_from(ConstByteView(edid, bytes));
  return changed;
}

const NvEvoBootHead* NvEvoDisplayDevice::boot_head(uint32_t c) const {
  if (c >= connector_count_ || connectors_[c].lit_head == ~0u) return nullptr;
  return boot_.find(connectors_[c].lit_head);
}

uint32_t NvEvoDisplayDevice::head_connector(uint32_t head) const {
  for (uint32_t c = 0; c < connector_count_; ++c) {
    if (connectors_[c].lit_head == head) return c;
  }
  return ~0u;
}

bool NvEvoDisplayDevice::fits_raster(const NvEvoBootHead& h, uint32_t width, uint32_t height) const {
  return width != 0 && height != 0 && width <= h.mode.hdisplay && height <= h.mode.vdisplay && nv_evo_framebuffer_pitch(width) != 0;
}

void NvEvoDisplayDevice::build_modes() {
  mode_count_ = 0;
  const NvEvoBootHead* h = boot_head(primary_);
  if (!h) return;
  const auto add = [this, h](uint32_t w, uint32_t ht) {
    if (!fits_raster(*h, w, ht) || mode_count_ >= kNvEvoMaxDeviceModes) return;
    for (uint32_t i = 0; i < mode_count_; ++i) {
      if (modes_[i].width == w && modes_[i].height == ht) return;
    }
    modes_[mode_count_++] = DisplayMode{w, ht};
  };
  add(h->mode.hdisplay, h->mode.vdisplay);   // the raster's own size first: shown 1:1
  const Connector& n = connectors_[primary_];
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
    if (connectors_[c].lit_head != ~0u) primary_ = c;
  }
  if (primary_ == ~0u) [[unlikely]] {
    primary_ = 0;
    return fail(NvEvoDisplayError::NoLitHead);
  }
  build_modes();
  // Every lit head shows the whole picture (a clone, as the VBIOS left it) at the primary monitor's raster size, scaled up to its own.
  const NvEvoBootHead* p = boot_head(primary_);
  Shown shown[kNvEvoMaxBootHeads];
  uint32_t count = 0;
  // A head whose raster is smaller than the picture keeps what the VBIOS shows (the scaler is not asked to shrink).
  for (uint32_t i = 0; i < boot_.count; ++i) {
    if (fits_raster(boot_.heads[i], p->mode.hdisplay, p->mode.vdisplay)) shown[count++] = Shown{boot_.heads[i].head, 0, 0, p->mode.hdisplay, p->mode.vdisplay};
  }
  current_ = 0;
  return show(shown, count, p->mode.hdisplay, p->mode.vdisplay);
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
  // Every head that showed the picture shows it again at the new size, as a clone.
  Shown shown[kNvEvoMaxBootHeads];
  uint32_t count = 0;
  for (uint32_t i = 0; i < shown_count_; ++i) {
    const NvEvoBootHead* h = boot_.find(shown_[i].head);
    if (h && fits_raster(*h, m.width, m.height)) shown[count++] = Shown{shown_[i].head, 0, 0, m.width, m.height};
  }
  if (count == 0) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  if (!show(shown, count, m.width, m.height)) return false;
  current_ = index;
  return true;
}

bool NvEvoDisplayDevice::show(const Shown* shown, uint32_t count, uint32_t fb_width, uint32_t fb_height) {
  const uint32_t pitch = nv_evo_framebuffer_pitch(fb_width);
  if (pitch == 0 || fb_height == 0 || fb_height > kMaxSurfaceSide) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  if (uint64_t{pitch} * fb_height > memory_.cpu.size()) [[unlikely]] return fail(NvEvoDisplayError::NoMemory);
  // Cleared before it is shown, so the monitor never shows what the memory held.
  ByteView picture = memory_.cpu.first(uint64_t{pitch} * fb_height);
  picture.fill(0);
  if (const NvEvoStatus s = commit(shown, count, fb_width, fb_height, pitch); s != NvEvoStatus::Ok) [[unlikely]] {
    status_ = s;
    return fail(NvEvoDisplayError::CommitFailed);
  }
  status_ = NvEvoStatus::Ok;
  error_ = NvEvoDisplayError::None;
  taken_over_ = true;
  for (uint32_t i = 0; i < count; ++i) shown_[i] = shown[i];
  shown_count_ = count;
  set_framebuffer(picture, fb_width, fb_height, pitch, true);   // A8R8G8B8: B, G, R, A in memory
  mark_all_dirty();
  return true;
}

NvEvoStatus NvEvoDisplayDevice::commit(const Shown* shown, uint32_t count, uint32_t fb_width, uint32_t fb_height, uint32_t pitch) {
  const bool nvd = chip_.family == NvEvoFamily::NvDisplay;
  if (chip_.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::GspOwned;
  if (chip_.family != NvEvoFamily::Evo1 && chip_.family != NvEvoFamily::Evo2 && !nvd) [[unlikely]] return NvEvoStatus::Unsupported;
  NvEvoMethodList& core = core_list_;
  core.clear();
  NvEvoCommitPlane planes[kNvEvoMaxBootHeads];
  uint32_t plane_count = 0;
  NvEvoCoreInterlock interlock;
  // The first commit restates what the VBIOS armed on every lit head (12.3.6), shown or not: the UPDATE makes the core's assembly state
  // the armed one, and a head left out would lose its OR. Nothing changes but the picture.
  if (!taken_over_) {
    for (uint32_t i = 0; i < boot_.count; ++i) {
      if (const NvEvoStatus st = nv_evo_takeover_methods(chip_, boot_.heads[i], core); st != NvEvoStatus::Ok) [[unlikely]] return st;
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    const Shown& s = shown[i];
    const NvEvoBootHead* b = boot_.find(s.head);
    if (b == nullptr || s.width == 0 || s.height == 0 || s.x > fb_width || s.width > fb_width - s.x || s.y > fb_height ||
        s.height > fb_height - s.y) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
    NvEvoViewportRequest vq;
    vq.input_width = s.width;
    vq.input_height = s.height;
    vq.mode_width = b->mode.hdisplay;
    vq.mode_height = b->mode.vdisplay;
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
    if (window >= windows_.size() || windows_[window] == nullptr) [[unlikely]] return NvEvoStatus::BadArgument;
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
  return nv_evo_commit(chip_, core_, c, sync_, time_);
}

bool NvEvoDisplayDevice::connector_info(uint32_t c, ConnectorInfo* out) const {
  if (c >= connector_count_ || out == nullptr) return false;
  const Connector& n = connectors_[c];
  *out = ConnectorInfo{};
  out->connected = n.connected;
  out->type = n.type;
  for (uint32_t i = 0; i < sizeof(out->name) && n.name[i] != 0; ++i) out->name[i] = n.name[i];
  if (const NvEvoBootHead* h = boot_head(c)) {
    out->preferred_width = h->mode.hdisplay;
    out->preferred_height = h->mode.vdisplay;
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
  const NvEvoBootHead* h = boot_head(c);
  return h != nullptr && fits_raster(*h, width, height);
}

uint32_t NvEvoDisplayDevice::device_modes(uint32_t c, MonitorMode* out, uint32_t capacity) const {
  const NvEvoBootHead* h = boot_head(c);
  if (h == nullptr || out == nullptr || capacity == 0) return 0;
  out[0] = MonitorMode{h->mode.hdisplay, h->mode.vdisplay, h->refresh_millihz, false, true};
  return 1;
}

bool NvEvoDisplayDevice::set_display_mode(uint32_t c, uint32_t width, uint32_t height) {
  kernel::ScopedMutex lock(mutex_);
  const NvEvoBootHead* h = boot_head(c);
  if (h == nullptr || !fits_raster(*h, width, height)) [[unlikely]] return fail(NvEvoDisplayError::NoMode);
  const Shown shown{h->head, 0, 0, width, height};
  if (!show(&shown, 1, width, height)) return false;
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (c == primary_ && modes_[i].width == width && modes_[i].height == height) current_ = i;
  }
  return true;
}

bool NvEvoDisplayDevice::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) {
  kernel::ScopedMutex lock(mutex_);
  if (placements == nullptr || count == 0 || count > kNvEvoMaxBootHeads) [[unlikely]] return fail(NvEvoDisplayError::BadLayout);
  Shown shown[kNvEvoMaxBootHeads];
  for (uint32_t i = 0; i < count; ++i) {
    const ScanoutPlacement& p = placements[i];
    const NvEvoBootHead* h = boot_head(p.connector);
    if (h == nullptr || !fits_raster(*h, p.width, p.height) || p.x > desktop_width || p.width > desktop_width - p.x || p.y > desktop_height ||
        p.height > desktop_height - p.y) [[unlikely]] {
      return fail(NvEvoDisplayError::BadLayout);
    }
    for (uint32_t k = 0; k < i; ++k) {
      if (placements[k].connector == p.connector) [[unlikely]] return fail(NvEvoDisplayError::BadLayout);
    }
    shown[i] = Shown{h->head, p.x, p.y, p.width, p.height};
  }
  return show(shown, count, desktop_width, desktop_height);
}

}  // namespace hardware::nv_evo
