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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kMinUsableChildSize = 33;
constexpr uint32_t kGeneralDefinitionsHeader = 5;
constexpr uint8_t kLetterCount = 9;   // A..I

// DVO_PORT_* code -> the letter it names (A = 0 ... I = 8), or 0xFF. HDMI x and DP x name the same DDI.
constexpr uint8_t kDvoLetter[21] = {
    0, 1, 2, 3,          // HDMI A-D
    0xFF, 0xFF, 4,       // LVDS, TV, CRT (letter E on the rows that allow it; checked by the caller)
    1, 2, 3,             // DP B-D
    0, 4, 4,             // DP A, DP E, HDMI E
    5, 5, 6, 6, 7, 7, 8, 8,   // DP/HDMI F, G, H, I
};
constexpr uint8_t kDvoCrt = 6;
constexpr uint8_t kDvoMipiA = 21, kDvoMipiC = 23;

// A letter A..I of a DVO or AUX code -> the DDI / AUX channel (Port numbering), per the platform rows of 8.6.4.
uint8_t letter_to_ddi(const DisplayInfo& info, uint8_t letter) {
  if (letter >= kLetterCount) [[unlikely]] return kNoPort;
  if (info.platform == Platform::RocketLake || info.platform == Platform::Dg1) {
    constexpr uint8_t map[kLetterCount] = {kPortA, kPortB, 3, 4, kNoPort, kNoPort, kNoPort, kNoPort, kNoPort};
    return map[letter];
  }
  if (info.platform == Platform::AlderLakeS) {   // and Raptor Lake-S (a subplatform of it)
    constexpr uint8_t map[kLetterCount] = {kPortA, 3, 4, 5, 6, kNoPort, kNoPort, kNoPort, kNoPort};
    return map[letter];
  }
  if (info.version >= 13) {
    constexpr uint8_t map[kLetterCount] = {kPortA, kPortB, kPortC, kPortDXelpd, kPortEXelpd, 3, 4, 5, 6};
    return map[letter];
  }
  return letter;   // version 9-12: direct (on version 12 D..I are TC1..TC6, the same port numbers)
}

// The AUX codes A..I in letter order.
constexpr uint8_t kAuxCodes[kLetterCount] = {0x40, 0x10, 0x20, 0x30, 0x50, 0x60, 0x70, 0x80, 0x90};

uint32_t iboost_value(uint32_t code) { return code == 0 ? 1u : code == 1 ? 3u : code == 2 ? 7u : 0u; }

uint32_t hdmi_rate_khz(uint32_t code) {
  constexpr uint32_t table[6] = {0, 297000, 165000, 594000, 340000, 300000};
  return code < 6 ? table[code] : 0u;
}

uint32_t dp_rate_khz(uint16_t bdb_version, uint32_t code) {
  if (bdb_version >= 230) {
    constexpr uint32_t table[8] = {0, 162000, 270000, 540000, 810000, 1000000, 1350000, 2000000};
    return table[code & 7u];
  }
  constexpr uint32_t table[4] = {810000, 540000, 270000, 162000};
  return code < 4 ? table[code] : 0u;
}

uint32_t bits(const uint8_t (&raw)[kChildDeviceBytes], uint32_t offset, uint32_t width, uint32_t shift, uint32_t count) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < width; ++i) value |= uint32_t{raw[offset + i]} << (8 * i);
  return (value >> shift) & ((1u << count) - 1u);
}

}  // namespace

const char* vbt_error_name(VbtError error) {
  switch (error) {
    case VbtError::None: return "ok";
    case VbtError::TooSmall: return "too small";
    case VbtError::BadSignature: return "no $VBT signature";
    case VbtError::BadVbtSize: return "vbt_size beyond the buffer";
    case VbtError::BdbOutOfRange: return "BDB beyond vbt_size";
    case VbtError::OutOfMemory: return "out of memory";
  }
  return "?";
}

uint8_t vbt_dvo_to_port(const DisplayInfo& info, uint8_t dvo_port, bool* dsi) {
  *dsi = false;
  if (dvo_port == kDvoMipiA || dvo_port == kDvoMipiC) {
    *dsi = true;
    const uint8_t port = dvo_port == kDvoMipiA ? kPortA : info.version >= 11 ? kPortB : kPortC;
    return info.has_port(port) ? port : kNoPort;
  }
  if (dvo_port >= sizeof(kDvoLetter) || kDvoLetter[dvo_port] == 0xFF) return kNoPort;
  const bool direct_rows = info.version <= 12 && info.platform != Platform::RocketLake && info.platform != Platform::Dg1 &&
                           info.platform != Platform::AlderLakeS;
  if (dvo_port == kDvoCrt && !direct_rows) return kNoPort;
  const uint8_t port = letter_to_ddi(info, kDvoLetter[dvo_port]);
  return port != kNoPort && info.has_port(port) ? port : kNoPort;
}

uint8_t vbt_aux_to_channel(const DisplayInfo& info, uint8_t code) {
  for (uint8_t letter = 0; letter < kLetterCount; ++letter) {
    if (kAuxCodes[letter] == code) return letter_to_ddi(info, letter);
  }
  return kNoPort;
}

uint8_t vbt_ddc_to_gmbus_pin(const DisplayInfo& info, PchType pch, uint8_t value) {
  struct Map {
    uint8_t count;
    uint8_t pins[9];
  };
  constexpr Map kCnp = {4, {1, 2, 4, 3}};
  constexpr Map kGen9Tgp = {3, {2, 9, 10}};
  constexpr Map kIcp = {9, {1, 2, 3, 9, 10, 11, 12, 13, 14}};
  constexpr Map kRklTgp = {4, {1, 2, 9, 10}};
  constexpr Map kAdls = {5, {1, 9, 10, 11, 12}};
  constexpr Map kAdlp = {6, {1, 2, 9, 10, 11, 12}};
  const Map* map = nullptr;
  if (info.discrete) {
    return value;   // DG1, DG2 (and Battlemage): the pin itself
  } else if (info.platform == Platform::AlderLakeP || pch_at_least(pch, PchType::Mtl)) {
    map = &kAdlp;
  } else if (info.platform == Platform::AlderLakeS) {
    map = &kAdls;
  } else if (info.platform == Platform::RocketLake && pch == PchType::Tgp) {
    map = &kRklTgp;
  } else if (pch == PchType::Tgp && info.version == 9) {
    map = &kGen9Tgp;
  } else if (pch_at_least(pch, PchType::Icp)) {
    map = &kIcp;
  } else if (pch == PchType::Cnp) {
    map = &kCnp;
  } else {
    return value;   // Sunrise Point, Broxton, Gemini Lake: the pin itself
  }
  return value >= 1 && value <= map->count ? map->pins[value - 1] : 0;
}

uint32_t vbt_expected_child_size(uint16_t v) {
  if (v < 106) return 22;
  if (v <= 110) return 27;
  if (v <= 194) return 33;
  if (v == 195) return 37;
  if (v <= 215) return 38;
  if (v <= 255) return 39;
  if (v <= 262) return 40;
  return 44;   // 263-264, and the newest known layout above
}

VbtError IntelDisplaySklVbt::take(ConstByteView buffer) {
  present_ = false;
  child_count_ = 0;
  if (buffer.size() < kVbtHeaderBytes) [[unlikely]] return VbtError::TooSmall;
  ByteReader in(buffer);
  const bool signature = in.u8() == '$' && in.u8() == 'V' && in.u8() == 'B' && in.u8() == 'T';
  if (!signature) [[unlikely]] return VbtError::BadSignature;
  (void)in.seek(0x18);
  const uint16_t vbt_size = in.le16();
  (void)in.seek(0x1C);
  const uint32_t bdb_offset = in.le32();
  if (!in.ok()) [[unlikely]] return VbtError::TooSmall;
  if (vbt_size > buffer.size() || vbt_size < kVbtHeaderBytes) [[unlikely]] return VbtError::BadVbtSize;
  if (bdb_offset > vbt_size || kBdbHeaderBytes > vbt_size - bdb_offset) [[unlikely]] return VbtError::BdbOutOfRange;
  ByteReader bdb(buffer.subview(bdb_offset, kBdbHeaderBytes));
  (void)bdb.seek(0x10);
  const uint16_t version = bdb.le16();
  const uint16_t header_size = bdb.le16();
  const uint16_t bdb_size = bdb.le16();
  if (!bdb.ok()) [[unlikely]] return VbtError::BdbOutOfRange;
  if (bdb_size > vbt_size - bdb_offset) [[unlikely]] return VbtError::BdbOutOfRange;
  bytes_.clear();
  if (!bytes_.append(buffer.first(vbt_size))) [[unlikely]] return VbtError::OutOfMemory;
  bdb_version_ = version;
  bdb_offset_ = bdb_offset;
  bdb_size_ = bdb_size;
  bdb_header_size_ = header_size;
  present_ = true;
  parse_children();
  return VbtError::None;
}

ConstByteView IntelDisplaySklVbt::block(uint8_t id) const {
  if (!present_) return ConstByteView();
  const ConstByteView bdb = bytes_.view().subview(bdb_offset_, bdb_size_);
  uint64_t index = bdb_header_size_;
  while (index <= bdb.size() && bdb.size() - index >= 3) {
    ByteReader header(bdb.subview(index));
    const uint8_t current = header.u8();
    uint64_t size = header.le16();
    uint64_t extra = 0;
    uint8_t sequence_version = 0;
    if (current == kBdbMipiSequence && header.peek_u8(0, &sequence_version) && sequence_version >= 3) {
      (void)header.u8();
      size = header.le32();   // block offset 4; the 5-byte sequence header is not counted
      if (!header.ok()) [[unlikely]] return ConstByteView();
      extra = 5;
    }
    index += 3;
    if (size > bdb.size() - index) [[unlikely]] return ConstByteView();   // runs past bdb_size: the walk stops
    if (current == id) {
      const uint64_t copy = size + extra <= bdb.size() - index ? size + extra : size;
      return bdb.subview(index, copy);
    }
    index += size;
  }
  return ConstByteView();
}

ConstByteView IntelDisplaySklVbt::bdb() const {
  if (!present_) return ConstByteView();
  return bytes_.view().subview(bdb_offset_, bdb_size_);
}

bool IntelDisplaySklVbt::offset_in_bdb(ConstByteView block_view, uint64_t* offset) const {
  const ConstByteView whole = bdb();
  if (whole.empty() || block_view.data() == nullptr) [[unlikely]] return false;
  // Compare as integers: the view is only accepted when it lies entirely inside the BDB.
  const uintptr_t start = reinterpret_cast<uintptr_t>(whole.data()), at = reinterpret_cast<uintptr_t>(block_view.data());
  if (at < start || at - start > whole.size() || block_view.size() > whole.size() - (at - start)) [[unlikely]] return false;
  *offset = at - start;
  return true;
}

void IntelDisplaySklVbt::decode_child(VbtChild& c) const {
  const uint16_t v = bdb_version_;
  c.handle = uint16_t(bits(c.raw, 0x00, 2, 0, 16));
  c.device_type = uint16_t(bits(c.raw, 0x02, 2, 0, 16));
  c.dvo_port = c.raw[0x10];
  c.ddc_code = c.raw[0x13];
  c.aux_code = c.raw[0x19];
  c.port = vbt_dvo_to_port(info_, c.dvo_port, &c.dsi);
  // Below version 12 port A cannot carry HDMI.
  if (info_.version < 12 && c.port == kPortA && !c.dsi && (c.device_type & kDeviceTypeTmds)) {
    c.device_type = uint16_t((c.device_type & ~kDeviceTypeTmds) | kDeviceTypeNotHdmi);
  }
  c.aux_channel = c.aux_code ? vbt_aux_to_channel(info_, c.aux_code) : kNoPort;
  c.gmbus_pin = vbt_ddc_to_gmbus_pin(info_, pch_, c.ddc_code);
  if (v >= 158) c.hdmi_level_shifter = uint8_t(bits(c.raw, 0x05, 1, 0, 5));
  if (v >= 204) c.hdmi_max_tmds_khz = hdmi_rate_khz(bits(c.raw, 0x05, 1, 5, 3));
  if (v >= 198) {
    c.compression_enable = bits(c.raw, 0x0A, 2, 1, 1);
    c.compression_method_cps = bits(c.raw, 0x0A, 2, 2, 1);
    c.compression_structure_index = uint8_t(bits(c.raw, 0x0A, 2, 8, 4));
  }
  if (v >= 184) c.lane_reversal = bits(c.raw, 0x17, 2, 1, 1);
  if (v >= 192) c.lspcon = bits(c.raw, 0x17, 2, 2, 1);
  if (v >= 196) {
    c.iboost = bits(c.raw, 0x17, 2, 3, 1);
    c.hpd_invert = bits(c.raw, 0x17, 2, 4, 1);
    c.dp_iboost = uint8_t(iboost_value(bits(c.raw, 0x25, 2, 0, 4)));
    c.hdmi_iboost = uint8_t(iboost_value(bits(c.raw, 0x25, 2, 4, 4)));
  }
  if (v >= 218) c.use_vbt_vswing = bits(c.raw, 0x17, 2, 5, 1);
  if (v >= 244) c.dp_max_lanes = uint8_t(bits(c.raw, 0x17, 2, 6, 2) + 1);
  if (v >= 195) c.type_c = bits(c.raw, 0x21, 1, 0, 1);
  if (v >= 209) c.thunderbolt = bits(c.raw, 0x21, 1, 1, 1);
  if (v >= 216) c.dp_max_link_rate_khz = dp_rate_khz(v, bits(c.raw, 0x25, 2, 8, 3));
  if (v >= 263) {
    const uint16_t mask = uint16_t(bits(c.raw, 0x28, 2, 0, 12));
    c.edp_rate_override = mask == 0xFFF ? 0 : mask;
  }
  if (v >= 264) {
    c.dedicated_external = bits(c.raw, 0x21, 1, 2, 1);
    c.dyn_port_over_tc = bits(c.raw, 0x21, 1, 3, 1);
    if (c.dedicated_external) c.type_c = c.thunderbolt = c.dyn_port_over_tc = false;
  }
}

void IntelDisplaySklVbt::parse_children() {
  child_count_ = 0;
  child_table_unusable_ = child_size_mismatch_ = false;
  const ConstByteView data = block(kBdbGeneralDefinitions);
  if (data.size() < kGeneralDefinitionsHeader) {
    child_table_unusable_ = true;   // block 2 missing or too short: no outputs from the VBT
    return;
  }
  const uint32_t entry_size = data[4];
  child_size_mismatch_ = entry_size != vbt_expected_child_size(bdb_version_);
  if (entry_size < kMinUsableChildSize) [[unlikely]] {
    child_table_unusable_ = true;
    return;
  }
  const uint64_t entries = (data.size() - kGeneralDefinitionsHeader) / entry_size;
  for (uint64_t i = 0; i < entries && child_count_ < kMaxChildDevices; ++i) {
    VbtChild child;
    const uint32_t copy = entry_size < kChildDeviceBytes ? entry_size : kChildDeviceBytes;
    ByteView(child.raw).first(copy).copy_from(data.subview(kGeneralDefinitionsHeader + i * entry_size, copy));
    if (child.raw[2] == 0 && child.raw[3] == 0) continue;   // device_type 0: an empty slot
    decode_child(child);
    if (child.port == kNoPort) continue;                     // a port the platform does not have
    children_[child_count_++] = child;
  }
}

void IntelDisplaySklVbt::use_defaults() {
  present_ = false;
  bdb_version_ = kDefaultBdbVersion;
  child_count_ = 0;
  child_table_unusable_ = child_size_mismatch_ = false;
  constexpr uint8_t kHdmiCode[kLetterCount] = {0, 1, 2, 3, 12, 14, 16, 18, 20};
  for (uint8_t port = 0; port < kPortCount && child_count_ < kMaxChildDevices; ++port) {
    if (!info_.has_port(port) || port_to_tc(info_, port) != 0xFF) continue;
    // Port E (the letter E on the direct rows) takes neither TMDS nor DP: it gets no default child.
    const bool letter_e = port == kPortE && info_.version <= 12;
    if (letter_e) continue;
    VbtChild c;
    // The HDMI code of the letter that names this port on this platform (the inverse of the 8.6.4 port map).
    uint8_t letter = 0;
    while (letter < kLetterCount && letter_to_ddi(info_, letter) != port) ++letter;
    if (letter == kLetterCount) [[unlikely]] continue;
    c.dvo_port = kHdmiCode[letter];
    c.port = port;
    c.device_type = kDeviceTypeDisplayPort;
    if (port != kPortA) c.device_type = uint16_t(c.device_type | kDeviceTypeTmds);
    else c.device_type = uint16_t(c.device_type | kDeviceTypeInternal);
    c.aux_channel = port;
    children_[child_count_++] = c;
  }
}

bool IntelDisplaySklVbt::aux_shared(uint32_t index) const {
  if (index >= child_count_) [[unlikely]] return false;
  const uint8_t aux = children_[index].aux_channel;
  if (aux == kNoPort || !children_[index].is_dp()) return false;
  for (uint32_t i = 0; i < child_count_; ++i) {
    if (i != index && children_[i].is_dp() && children_[i].aux_channel == aux) return true;
  }
  return false;
}

}  // namespace hardware::intel_display_skl
