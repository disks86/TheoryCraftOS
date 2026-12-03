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

#include "Hardware/VideoCodec/Software/Mpeg4Headers.hpp"

namespace hardware {
namespace mpeg4 {

// ISO/IEC 14496-2 Table 6-... (default_intra_quant_matrix, default_nonintra_quant_matrix), in raster order.
const uint8_t kDefaultIntraMatrix[64] = {
    8,  17, 18, 19, 21, 23, 25, 27,  17, 18, 19, 21, 23, 25, 27, 28,  20, 21, 22, 23, 24, 26, 28, 30,  21, 22, 23, 24, 26, 28, 30, 32,
    22, 23, 24, 26, 28, 30, 32, 35,  23, 24, 26, 28, 30, 32, 35, 38,  25, 26, 28, 30, 32, 35, 38, 41,  27, 28, 30, 32, 35, 38, 41, 45};
const uint8_t kDefaultNonIntraMatrix[64] = {
    16, 17, 18, 19, 20, 21, 22, 23,  17, 18, 19, 20, 21, 22, 23, 24,  18, 19, 20, 21, 22, 23, 24, 25,  19, 20, 21, 22, 23, 24, 26, 27,
    20, 21, 22, 23, 25, 26, 27, 28,  21, 22, 23, 24, 26, 27, 28, 30,  22, 23, 24, 26, 27, 28, 30, 31,  23, 24, 25, 27, 28, 30, 31, 33};
// The zigzag scan: kZigzag[i] is the raster position of scan position i.
const uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20,
                             13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45,
                             38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

namespace {

// Bits from the start of a byte range; reading past the end sets `overrun` and yields zeros, so a cut header is noticed at the end of a parse, never read beyond.
class Bits {
 public:
  explicit Bits(ConstByteView data) : data_(data) {}
  uint32_t u(uint32_t n) {   // n <= 32
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v = (v << 1) | bit();
    return v;
  }
  uint32_t bit() {
    const uint64_t byte = pos_ >> 3;
    if (byte >= data_.size()) {
      overrun_ = true;
      return 0;
    }
    const uint32_t b = (data_[byte] >> (7 - (pos_ & 7))) & 1;
    ++pos_;
    return b;
  }
  // A marker bit must be 1.
  bool marker() {
    if (bit() != 1) bad_marker_ = true;
    return !bad_marker_;
  }
  bool ok() const { return !overrun_ && !bad_marker_; }
  uint64_t position() const { return pos_; }

 private:
  ConstByteView data_;
  uint64_t pos_ = 0;
  bool overrun_ = false, bad_marker_ = false;
};

uint32_t bits_for(uint32_t resolution) {   // av_log2(resolution - 1) + 1, at least 1
  uint32_t bits = 1;
  while (bits < 16 && (1u << bits) < resolution) ++bits;
  return bits;
}

// The studio profile object types (Simple Studio 14, Core Studio 15) have another layer header.
bool studio_object_type(uint8_t type) { return type == 14 || type == 15; }

bool parse_vol(ConstByteView body, uint8_t profile_and_level, Vol* vol) {
  Bits b(body);
  Vol v;
  v.profile_and_level = profile_and_level;
  b.u(1);   // random_accessible_vol
  const uint32_t object_type = b.u(8);
  if (studio_object_type(static_cast<uint8_t>(object_type))) return false;
  v.object_type = static_cast<uint8_t>(object_type);
  if (b.u(1)) {   // is_object_layer_identifier
    v.is_object_layer_identifier = true;
    v.verid = static_cast<uint8_t>(b.u(4));
    b.u(3);   // video_object_layer_priority
  }
  if (b.u(4) == 15) {   // aspect_ratio_info: extended_PAR
    b.u(8);
    b.u(8);
  }
  if (b.u(1)) {   // vol_control_parameters
    v.vol_control_parameters = true;
    if (b.u(2) != 1) return false;   // chroma_format: 4:2:0 only
    v.low_delay = b.u(1) != 0;
    if (b.u(1)) {   // vbv_parameters
      b.u(15); b.marker();   // first_half_bit_rate
      b.u(15); b.marker();   // latter_half_bit_rate
      b.u(15); b.marker();   // first_half_vbv_buffer_size
      b.u(3);                // latter_half_vbv_buffer_size
      b.u(11); b.marker();   // first_half_vbv_occupancy
      b.u(15); b.marker();   // latter_half_vbv_occupancy
    }
  } else {
    // Without control parameters the Simple and Advanced Simple object types (1 and 17) are taken to have no B planes, as FFmpeg does.
    v.low_delay = object_type == 1 || object_type == 17;
  }
  if (b.u(2) != 0) return false;   // video_object_layer_shape: rectangular only
  b.marker();
  v.time_increment_resolution = b.u(16);
  if (v.time_increment_resolution == 0) return false;
  v.time_increment_bits = bits_for(v.time_increment_resolution);
  b.marker();
  if (b.u(1)) {   // fixed_vop_rate
    v.fixed_vop_rate = true;
    b.u(v.time_increment_bits);   // fixed_vop_time_increment
  }
  b.marker();
  v.width = b.u(13);
  b.marker();
  v.height = b.u(13);
  b.marker();
  if (v.width == 0 || v.height == 0) return false;
  v.interlaced = b.u(1) != 0;
  v.obmc_disable = b.u(1) != 0;
  // sprite_enable (Table 6-19): a flag in a version 1 layer (1: static sprites), else 00 none, 01 static, 10 GMC, 11 reserved.
  const uint32_t sprite_enable = v.verid == 1 ? b.u(1) : b.u(2);
  if (sprite_enable == 3) return false;
  if (sprite_enable == 1) {   // static sprites (7.8)
    v.static_sprite = true;
    auto signed13 = [](uint32_t raw) { return static_cast<int32_t>(raw & 0xFFF) - static_cast<int32_t>(raw & 0x1000); };
    v.sprite_width = b.u(13);
    b.marker();
    v.sprite_height = b.u(13);
    b.marker();
    v.sprite_left = signed13(b.u(13));
    b.marker();
    v.sprite_top = signed13(b.u(13));
    b.marker();
    if (v.sprite_width == 0 || v.sprite_height == 0) return false;
    v.warping_points = static_cast<uint8_t>(b.u(6));
    if (v.warping_points > 4) return false;   // (0 stationary, 1 translation, 2 and 3 affine, 4 perspective)
    v.warping_accuracy = static_cast<uint8_t>(b.u(2));
    v.sprite_brightness_change = b.u(1) != 0;
    // low_latency_sprite_enable: low latency sprites (the sprite sent in pieces and updates inside S planes, sprite_transmit_mode) are not decoded.
    if (b.u(1)) return false;
  } else if (sprite_enable == 2) {   // GMC
    v.gmc = true;
    v.warping_points = static_cast<uint8_t>(b.u(6));
    if (v.warping_points > 3) return false;
    v.warping_accuracy = static_cast<uint8_t>(b.u(2));
    if (b.u(1)) return false;   // sprite_brightness_change (not with GMC: the M4IF interoperability clarification)
  }
  if (b.u(1)) return false;                                  // not_8_bit
  v.quant_type_mpeg = b.u(1) != 0;
  for (uint32_t i = 0; i < 64; ++i) {
    v.intra_matrix[i] = kDefaultIntraMatrix[kZigzag[i]];
    v.non_intra_matrix[i] = kDefaultNonIntraMatrix[kZigzag[i]];
  }
  if (v.quant_type_mpeg) {
    // Each matrix: up to 64 values in scan order; a zero ends the list and the last value is repeated.
    uint8_t* const matrices[2] = {v.intra_matrix, v.non_intra_matrix};
    for (uint8_t* matrix : matrices) {
      if (!b.u(1)) continue;   // load_intra_quant_mat / load_nonintra_quant_mat
      uint32_t i = 0, last = 0;
      for (; i < 64; ++i) {
        const uint32_t value = b.u(8);
        if (value == 0 || !b.ok()) break;
        last = value;
        matrix[i] = static_cast<uint8_t>(value);
      }
      if (last == 0) return false;
      for (; i < 64; ++i) matrix[i] = static_cast<uint8_t>(last);
    }
  }
  if (v.verid != 1) v.quarter_sample = b.u(1) != 0;
  if (!b.u(1)) return false;   // complexity_estimation_disable: the estimation headers are not understood
  v.resync_marker_disable = b.u(1) != 0;
  v.data_partitioned = b.u(1) != 0;
  if (v.data_partitioned) v.reversible_vlc = b.u(1) != 0;
  if (v.verid != 1) {
    if (b.u(1)) return false;   // newpred_enable
    if (b.u(1)) return false;   // reduced_resolution_vop_enable
  }
  if (b.u(1)) return false;     // scalability
  if (!b.ok()) [[unlikely]] return false;
  *vol = v;
  return true;
}

bool parse_vop(ConstByteView body, const Vol& vol, Vop* vop) {
  Bits b(body);
  Vop v;
  v.type = static_cast<VopType>(b.u(2));
  while (b.bit()) {   // modulo_time_base: ones, then a zero
    if (++v.modulo_time_base > 4096 || !b.ok()) return false;
  }
  b.marker();
  v.time_increment = b.u(vol.time_increment_bits);
  b.marker();
  v.coded = b.u(1) != 0;
  if (!b.ok()) [[unlikely]] return false;
  if (v.type == VopType::S) return false;   // (no sprites)
  *vop = v;
  return true;
}

bool parse_vop_full(ConstByteView body, const Vol& vol, VopHeader* header) {
  Bits b(body);
  VopHeader h;
  h.type = static_cast<VopType>(b.u(2));
  while (b.bit()) {
    if (++h.modulo_time_base > 4096 || !b.ok()) return false;
  }
  b.marker();
  h.time_increment = b.u(vol.time_increment_bits);
  b.marker();
  h.coded = b.u(1) != 0;
  if (!b.ok()) [[unlikely]] return false;
  if (h.type == VopType::S && !vol.gmc && !vol.static_sprite) return false;
  if (vol.static_sprite && (h.type == VopType::P || h.type == VopType::B)) return false;   // (7.8.1: an I plane, the sprite, then S planes only)
  if (h.coded) {
    if (h.type == VopType::P || (h.type == VopType::S && vol.gmc)) h.rounding_type = b.u(1) != 0;
    h.intra_dc_vlc_thr = static_cast<uint8_t>(b.u(3));
    if (vol.interlaced) {
      h.top_field_first = b.u(1) != 0;
      h.alternate_vertical_scan = b.u(1) != 0;
    }
    if (h.type == VopType::S) {
      // 6.2.5.4 sprite_trajectory(): per point dmv_length (Table B-33: 00, 010 ... 110, 1110, 11110, ...), then the value, and a marker after each.
      for (uint32_t i = 0; i < vol.warping_points; ++i) {
        for (int c = 0; c < 2; ++c) {
          uint32_t length;
          if (b.u(1) == 0) {
            length = b.u(1) ? 1 : 0;   // 00 -> 0, 01x -> 1, 2 (below)
            if (length == 1) length = b.u(1) ? 2 : 1;
          } else {
            const uint32_t two = b.u(2);   // 100 -> 3, 101 -> 4, 110 -> 5, 111.. -> 6 and more
            if (two < 3) {
              length = 3 + two;
            } else {
              length = 6;
              while (b.u(1)) {
                if (++length > 14 || !b.ok()) return false;
              }
            }
          }
          int32_t value = 0;
          if (length) {
            const uint32_t raw = b.u(length);
            value = (raw >> (length - 1)) ? static_cast<int32_t>(raw) : static_cast<int32_t>(raw) - (1 << length) + 1;
          }
          h.sprite_trajectory[i][c] = value;
          b.marker();
        }
      }
      if (vol.static_sprite) {
        // brightness_change_factor() (Table B-34): a length code 0, 10, 110, 1110, 1111, then 5, 6, 7, 9 or 10 bits: -16..-1 / 1..16, -48..-17 / 17..48,
        // -112..-49 / 49..112, 113..624, 625..1648 (0 is not in the table).
        if (vol.sprite_brightness_change) {
          uint32_t prefix = 0;
          while (prefix < 4 && b.u(1)) ++prefix;
          static const uint8_t kBits[5] = {5, 6, 7, 9, 10};
          static const int32_t kLow[3] = {16, 48, 112};
          const uint32_t raw = b.u(kBits[prefix]);
          if (prefix < 3) {
            const uint32_t half = 1u << (kBits[prefix] - 1);
            h.brightness_change_factor = raw < half ? static_cast<int32_t>(raw) - kLow[prefix] : static_cast<int32_t>(raw) - 15;
          } else {
            h.brightness_change_factor = static_cast<int32_t>(raw) + (prefix == 3 ? 113 : 625);
          }
        }
        // (low latency sprites would have their pieces here.) next_start_code(): the S plane of a static sprite has nothing more.
        if (!b.ok()) [[unlikely]] return false;
        h.header_bits = b.position();
        *header = h;
        return true;
      }
    }
    h.quant = static_cast<uint8_t>(b.u(5));   // quant_precision is 5 for 8-bit video
    if (h.quant == 0) return false;
    if (h.type != VopType::I) {
      h.fcode_forward = static_cast<uint8_t>(b.u(3));
      if (h.fcode_forward == 0) return false;
    }
    if (h.type == VopType::B) {
      h.fcode_backward = static_cast<uint8_t>(b.u(3));
      if (h.fcode_backward == 0) return false;
    }
    if (!b.ok()) [[unlikely]] return false;
  }
  h.header_bits = b.position();
  *header = h;
  return true;
}

}  // namespace

bool parse_vol_header(ConstByteView body, uint8_t profile_and_level, Vol* vol) { return parse_vol(body, profile_and_level, vol); }

bool parse_vop_header(ConstByteView body, const Vol& vol, VopHeader* header) { return parse_vop_full(body, vol, header); }

bool is_short_header(ConstByteView data) { return data.size() >= 3 && data[0] == 0 && data[1] == 0 && (data[2] & 0xFC) == 0x80; }

bool parse_short_header(ConstByteView data, const ShortHeader* previous, ShortHeader* header) {
  // H.263 Table 1 / ISO/IEC 14496-2 Table 6-25: the source formats.
  static const uint16_t kFormats[6][2] = {{0, 0}, {128, 96}, {176, 144}, {352, 288}, {704, 576}, {1408, 1152}};
  // H.263 Table 6: the address lengths of a slice's first macroblock.
  static const uint32_t kMbaMax[6] = {47, 98, 395, 1583, 6335, 9215};
  static const uint8_t kMbaLength[7] = {6, 7, 9, 11, 13, 14, 14};
  if (!is_short_header(data)) return false;
  Bits b(data);
  ShortHeader h;
  b.u(22);   // the picture start code
  h.temporal_reference = static_cast<uint8_t>(b.u(8));
  if (b.u(1) != 1 || b.u(1) != 0) return false;   // PTYPE bit 1 (always 1) and 2 (always 0: distinguishes the header from H.261)
  b.u(3);                                          // split screen, document camera, freeze picture release
  uint32_t format = b.u(3);
  if (format == 0) return false;
  if (format <= 5) {
    h.width = kFormats[format][0];
    h.height = kFormats[format][1];
    h.inter = b.u(1) != 0;
    h.long_vectors = b.u(1) != 0;
    if (b.u(1)) return false;                      // syntax-based arithmetic coding
    h.advanced_prediction = b.u(1) != 0;
    if (b.u(1)) h.pb = 1;                          // PB-frames (Annex G)
    if (h.pb && !h.inter) return false;
    h.quant = static_cast<uint8_t>(b.u(5));
    h.continuous_presence = b.u(1) != 0;
    if (h.continuous_presence) b.u(2);             // PSBI
    h.tr = h.temporal_reference;
  } else {
    // 5.1.4 PLUSPTYPE.
    h.plus = true;
    const uint32_t ufep = b.u(3);
    if (ufep == 1) {
      format = b.u(3);
      h.custom_pcf = b.u(1) != 0;
      h.umv_plus = b.u(1) != 0;
      if (b.u(1)) return false;                    // SAC
      h.advanced_prediction = b.u(1) != 0;
      h.advanced_intra = b.u(1) != 0;
      h.deblocking = b.u(1) != 0;
      h.slice_structured = b.u(1) != 0;
      if (b.u(1) || b.u(1)) return false;          // reference picture selection, independent segment decoding
      h.alternative_inter_vlc = b.u(1) != 0;
      h.modified_quant = b.u(1) != 0;
      if (b.u(1) != 1 || b.u(3) != 0) return false;   // (start code emulation bit, reserved)
      if (format == 0 || format == 7) return false;
    } else if (ufep == 0 && previous && previous->plus) {
      h = *previous;
      h.plus = true;
      h.pb = 0;
      h.b_picture = false;
      h.trb = h.dbquant = 0;
      format = 0;                                  // (the size is the previous one's)
    } else {
      return false;
    }
    const uint32_t type = b.u(3);                  // MPPTYPE: I, P, Improved PB, B (EI, EP: scalability layers, not decoded)
    if (type > 3) return false;
    h.inter = type != 0;
    if (type == 2) h.pb = 2;
    h.b_picture = type == 3;
    if (b.u(1) || b.u(1)) return false;            // reference picture resampling, reduced resolution update
    h.no_rounding = b.u(1) != 0;
    if (b.u(2) != 0 || b.u(1) != 1) return false;  // reserved, start code emulation bit
    h.continuous_presence = b.u(1) != 0;
    if (h.continuous_presence) b.u(2);
    if (ufep == 1) {
      if (format == 6) {
        // 5.1.5 CPFMT: aspect ratio, width / 4 - 1, a marker, height / 4.
        const uint32_t par = b.u(4);
        h.width = (b.u(9) + 1) * 4;
        if (b.u(1) != 1) return false;
        h.height = b.u(9) * 4;
        if (par == 15) b.u(16);                    // the extended pixel aspect ratio
        if (h.width == 0 || h.height == 0) return false;
      } else {
        h.width = kFormats[format][0];
        h.height = kFormats[format][1];
      }
      if (h.custom_pcf) {
        // 5.1.7 CPCFC: the clock is 1 800 000 / (divisor * (1000 + conversion code)) Hz.
        const uint32_t code = b.u(1), divisor = b.u(7);
        if (divisor == 0) return false;
        h.tick_us = static_cast<uint32_t>((uint64_t{divisor} * (1000 + code) * 1000000 + 900000) / 1800000);
      }
    }
    h.tr = h.temporal_reference;
    if (h.custom_pcf) h.tr = static_cast<uint16_t>(h.tr | (b.u(2) << 8));   // ETR
    if (ufep == 1) {
      if (h.umv_plus && b.u(1) == 0) b.u(1);       // UUI
      if (h.slice_structured && b.u(2) != 0) return false;   // SSS: rectangular or arbitrarily ordered slices
    }
    if (h.b_picture) {
      if (b.u(4) != 1) return false;               // ELNUM: the base layer only
      if (ufep == 1 && b.u(4) != 1) return false;  // RLNUM
    }
    h.quant = static_cast<uint8_t>(b.u(5));
  }
  if (h.pb) {
    h.trb = static_cast<uint8_t>(b.u(h.custom_pcf ? 5 : 3));   // TRB
    h.dbquant = static_cast<uint8_t>(b.u(2));                  // DBQUANT
    if (h.trb == 0) return false;
  }
  if (h.quant == 0) return false;
  for (int spare = 0; b.u(1); ++spare) {           // PEI and PSPARE
    if (spare > 256 || !b.ok()) return false;
    b.u(8);
  }
  if (h.slice_structured) {
    // The first slice's header: SEPB1, MBA, SEPB2.
    const uint32_t mbs = ((h.width + 15) / 16) * ((h.height + 15) / 16);
    int k = 0;
    while (k < 6 && mbs - 1 > kMbaMax[k]) ++k;
    if (b.u(1) != 1) return false;
    h.first_mb = b.u(kMbaLength[k]);
    if (b.u(1) != 1) return false;
  }
  if (!b.ok()) [[unlikely]] return false;
  h.header_bits = b.position();
  *header = h;
  return true;
}

bool parse_packet(ConstByteView data, const Vol* current, Packet* packet) {
  Packet out;
  const Vol* vol = current;
  uint8_t profile_and_level = current ? current->profile_and_level : 0;
  const uint64_t n = data.size();
  // Start codes: 00 00 01 xx. A unit runs to the next one.
  auto next_start = [&](uint64_t from) {
    for (uint64_t i = from; i + 3 < n; ++i)
      if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) return i;
    return n;
  };
  uint64_t at = next_start(0);
  while (at < n) {
    const uint8_t code = data[at + 3];
    const uint64_t begin = at + 4, end = next_start(begin);
    const ConstByteView body = data.subview(begin, end - begin);
    if (code == 0xB0) {
      if (body.size() < 1) [[unlikely]] return false;
      profile_and_level = body[0];
    } else if (code >= 0x20 && code <= 0x2F) {
      Vol v;
      if (!parse_vol(body, profile_and_level, &v) || v.gmc || v.static_sprite) return false;   // (this parse takes no sprites at all)
      out.vol = v;
      out.has_vol = true;
      vol = &out.vol;
    } else if (code == 0xB6) {
      if (!vol) return false;
      Vop vop;
      if (!parse_vop(body, *vol, &vop)) [[unlikely]] return false;
      if (out.vop_count++ == 0) out.vop = vop;
    }
    at = end;
  }
  if (!out.has_vol && out.vop_count == 0) return false;
  *packet = out;
  return true;
}

}  // namespace mpeg4
}  // namespace hardware
