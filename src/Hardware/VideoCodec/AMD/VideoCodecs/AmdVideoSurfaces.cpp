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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSurfaces.hpp"

namespace hardware::amd_video {

namespace {

constexpr bool side_ok(uint32_t side) { return side - 1u < kMaxPictureSide; }   // 1..kMaxPictureSide

// The AV1 context of 9.3 from its frame-context size F.
constexpr uint64_t av1_bytes(uint64_t frame_context, bool version2) {
  const uint64_t base = 13 * frame_context + 9ull * 64 * 34 * 512 + 9ull * 64 * 34 * 256 * 5;
  const uint64_t p64 = align_up(32 * 68, 256) * 2, p128 = align_up(32 * 34, 256) * 2;
  auto larger = [](uint64_t a, uint64_t b) { return a > b ? a : b; };
  const uint64_t lf = larger(p64 * 27, p128 * 47);
  if (version2) return base + (lf + 68 * align_up(80 * 3 * 32, 256)) * 2 + 68 * 512;
  return base + (lf + larger(p64 * 51, p128 * 97) + larger(p64 * 21, p128 * 37) + larger(p64 * 6, p128 * 10)) * 2 + 68 * 512;
}
static_assert(av1_bytes(22528, false) == 36416512);
static_assert(av1_bytes(20480, false) == 36389888);
static_assert(av1_bytes(20480, true) == 36688896);

constexpr bool vcn5(IpVersion v) { return v.major >= 5; }

}  // namespace

bool avc_context_bytes(uint32_t width, uint32_t height, uint32_t refs, uint64_t* out) {
  if (!side_ok(width) || !side_ok(height) || refs - 1u >= kMaxDecodeReferences) [[unlikely]] return false;
  const uint64_t mbs = div_up(width, 16) * div_up(height, 16);
  *out = refs * align_up(mbs * 192, 256);
  return true;
}

bool hevc_context_bytes(uint32_t width, uint32_t height, uint32_t refs, bool ten_bit, uint64_t* out) {
  if (!side_ok(width) || !side_ok(height) || refs - 1u >= kMaxDecodeReferences) [[unlikely]] return false;
  if (!ten_bit) {
    *out = (uint64_t{width} + 255) / 16 * ((uint64_t{height} + 255) / 16) * 16 * refs + 52 * 1024;
    return true;
  }
  const uint64_t w = align_up(width, 16), h = align_up(height, 16);
  const uint64_t row = align_up(div_up(w, 64) * 16 * 16, 256);
  const uint64_t m = div_up(h * 8, 2048);
  *out = refs * row * div_up(h, 64) + 4096 / 16 * (32 + 64) + 2 * (m * 2 * 2048 + 1024);
  return true;
}

bool vp9_context_bytes(VcnModel vcn, bool ten_bit, uint64_t* out) {
  if (vcn == VcnModel::None) [[unlikely]] return false;
  uint64_t bytes = 2304 * 5;
  if (vcn == VcnModel::Vcn10) {
    bytes += 32 * 2 * 64 * 64 + 9 * 64 * 2 * 64 * 64 + 8 * 2 * 4096;
  } else {
    bytes += 32 * 2 * 128 * 68 + 9ull * 64 * 2 * 128 * 68 + 8 * 2 * 2 * 8192;
  }
  if (ten_bit) bytes += 8 * 2 * 4096;
  *out = bytes;
  return true;
}

Optional<Av1ContextVersion> av1_context_version(VcnModel vcn) {
  switch (vcn) {
    case VcnModel::Vcn30: return Av1ContextVersion::V0;
    case VcnModel::Vcn40:
    case VcnModel::Vcn403:
    case VcnModel::Vcn405: return Av1ContextVersion::V1;
    case VcnModel::Vcn50:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502: return Av1ContextVersion::V2;
    case VcnModel::None:
    case VcnModel::Vcn10:
    case VcnModel::Vcn20:
    case VcnModel::Vcn25: break;
  }
  return {};
}

uint64_t av1_context_bytes(Av1ContextVersion version) {
  switch (version) {
    case Av1ContextVersion::V0: return av1_bytes(22528, false);
    case Av1ContextVersion::V1: return av1_bytes(20480, false);
    case Av1ContextVersion::V2: return av1_bytes(20480, true);
  }
  return av1_bytes(20480, true);
}

uint32_t uvd_dpb_alignment(UvdModel uvd) { return uvd == UvdModel::Uvd70 ? 32 : 16; }

uint32_t vcn_dpb_alignment(VcnModel vcn, DecodeCodec codec, uint32_t width) {
  if (vcn == VcnModel::Vcn50 || vcn == VcnModel::Vcn501 || vcn == VcnModel::Vcn502) return 64;
  const bool deep = codec == DecodeCodec::Hevc10 || codec == DecodeCodec::Vp9 || codec == DecodeCodec::Av1;
  const bool vcn2_or_later = vcn != VcnModel::None && vcn != VcnModel::Vcn10;
  return vcn2_or_later && width > 32 && deep ? 64 : 32;
}

Optional<EncodeAlignment> encode_alignment(EncodeEngine engine, EncodeCodec codec, IpVersion vcn) {
  switch (engine) {
    case EncodeEngine::Vce:
      if (codec == EncodeCodec::H264) return EncodeAlignment{16, 16};
      return {};
    case EncodeEngine::UvdEnc:
      if (codec == EncodeCodec::Hevc) return EncodeAlignment{64, 16};
      return {};
    case EncodeEngine::Vcn: break;
  }
  if (vcn_model(vcn) == VcnModel::None) [[unlikely]] return {};
  switch (codec) {
    case EncodeCodec::H264: return EncodeAlignment{16, 16};
    case EncodeCodec::Hevc: return EncodeAlignment{64, 16};
    case EncodeCodec::Av1:
      if (vcn.major == 4) return EncodeAlignment{64, 16};
      if (vcn.major == 5 && vcn.minor == 0) return EncodeAlignment{8, 2};
      if (vcn.major == 5 && vcn.minor == 3) return EncodeAlignment{1, 1};
      return {};
  }
  return {};
}

bool encode_session_size(EncodeEngine engine, EncodeCodec codec, IpVersion vcn, uint32_t width, uint32_t height, EncodeSessionSize* out) {
  if (!side_ok(width) || !side_ok(height)) [[unlikely]] return false;
  const Optional<EncodeAlignment> a = encode_alignment(engine, codec, vcn);
  if (!a.has_value()) [[unlikely]] return false;
  EncodeSessionSize size;
  size.width = static_cast<uint32_t>(align_up(width, a.value().width));
  size.height = static_cast<uint32_t>(align_up(height, a.value().height));
  if (codec == EncodeCodec::Av1 && a.value().height == 16 && height % 8 == 0 && height % 16 != 0) size.height = height + 2;
  *out = size;
  return true;
}

bool encode_dpb_layout(const EncodeDpbParams& p, EncodeDpbLayout* out) {
  const VcnModel model = vcn_model(p.vcn);
  if (model == VcnModel::None || !side_ok(p.width) || !side_ok(p.height)) [[unlikely]] return false;
  if (p.pictures - 1u >= kEncodeMaxReconstructed) [[unlikely]] return false;
  const uint32_t scale = p.pre_encode_scale;
  if (scale != 0 && scale != 1 && scale != 2 && scale != 4) [[unlikely]] return false;
  if (p.codec == EncodeCodec::Av1 && p.vcn.major < 4) [[unlikely]] return false;   // AV1 encode starts with VCN 4
  const bool h264 = p.codec == EncodeCodec::H264, av1 = p.codec == EncodeCodec::Av1;
  const bool b_frames = h264 && p.b_frames;
  constexpr uint64_t A = kEncodeBufferAlignment;

  EncodeDpbLayout l;
  const uint32_t unit = h264 ? 16 : 64;
  l.aligned_width = static_cast<uint32_t>(align_up(p.width, unit));
  l.aligned_height = static_cast<uint32_t>(align_up(p.height, unit));
  l.pitch = static_cast<uint32_t>(align_up(l.aligned_width, A));
  const uint64_t dpb_height = l.aligned_height > 256 ? l.aligned_height : 256;
  l.luma_bytes = align_up(uint64_t{l.pitch} * dpb_height, A);
  l.chroma_bytes = align_up(l.luma_bytes / 2, A);
  l.colocated_bytes = align_up(l.aligned_width / 16, 64) / 2 * (l.aligned_height / 16);
  if (scale != 0) {
    l.pre_pitch = static_cast<uint32_t>(align_up(l.aligned_width / scale, A));
    const uint64_t pre_h = align_up(l.aligned_height / scale, A);
    l.pre_height = static_cast<uint32_t>(pre_h > 256 ? pre_h : 256);
    l.pre_input_pitch = p.preenc_pitch_workaround ? l.pitch : l.pre_pitch;
    l.pre_input_plane_bytes = align_up(uint64_t{l.pre_input_pitch} * l.pre_height, A);
    l.pre_luma_bytes = align_up(uint64_t{l.pre_pitch} * l.pre_height, A);
    l.pre_chroma_bytes = align_up(l.pre_luma_bytes / 2, A);
    // Search units: blocks of the reconstruction unit in the full picture and in the quarter-size (width and height / 4) picture.
    const uint64_t full = div_up(l.aligned_width, unit) * div_up(l.aligned_height, unit);
    const uint64_t pre = div_up(l.aligned_width >> 2, unit) * div_up(l.aligned_height >> 2, unit);
    if (!vcn5(p.vcn)) {
      if (!b_frames) l.search_map_bytes = align_up((h264 ? pre * 4 + full : pre * 52 + full) * 4, A);
    } else if (!(p.vcn.major == 5 && p.vcn.minor == 0 && p.vcn.revision == 0)) {
      if (!b_frames) l.search_map_bytes = align_up(h264 ? full * 8 : full * 24, A);
    }
    l.has_search_map = l.search_map_bytes != 0;
  }
  if (p.ten_bit) {
    l.luma_bytes *= 2, l.chroma_bytes *= 2, l.pre_input_plane_bytes *= 2, l.pre_luma_bytes *= 2, l.pre_chroma_bytes *= 2;
  }
  l.has_colocated = b_frames;
  l.has_sdb = av1;

  uint64_t offset = 0;
  auto place_picture = [&](EncodePicture& picture, uint64_t luma, uint64_t chroma, bool with_av1) {
    picture.luma = offset;
    offset += luma;
    picture.chroma = offset;
    offset += chroma;
    if (with_av1) {
      picture.av1_cdf = offset;
      offset += kEncodeAv1CdfBytes;
      picture.av1_cdef = offset;
      offset += kEncodeAv1CdefBytes;
    }
  };
  auto place_rgb = [&] {
    if (scale == 0) return;
    for (uint64_t& plane : l.rgb) {
      plane = offset;
      offset += l.pre_input_plane_bytes;
    }
  };

  if (!vcn5(p.vcn)) {
    l.chroma_pitch = l.pitch;
    if (b_frames) {
      l.colocated = offset;
      offset += l.colocated_bytes;
    }
    if (l.has_search_map) {
      l.search_map = offset;
      offset += l.search_map_bytes;
    }
    place_rgb();
    if (av1) {
      l.sdb = offset;
      offset += kEncodeAv1SdbContextBytes;
    }
    for (uint32_t i = 0; i < p.pictures; ++i) {
      place_picture(l.picture[i], l.luma_bytes, l.chroma_bytes, av1);
      if (scale != 0) place_picture(l.pre_picture[i], l.pre_luma_bytes, l.pre_chroma_bytes, av1);
    }
    l.dpb_bytes = offset;
    *out = l;
    return true;
  }

  // VCN 5: the DPB holds the AV1 context, the pre-encode planes and the pictures; the metadata buffer the search map and per picture
  // the metadata, the H.264 colocated buffer and the AV1 CDF and CDEF contexts.
  l.chroma_pitch = l.pitch / 2;
  if (av1) {
    l.sdb = offset;
    offset += kEncodeAv1SdbContextBytes;
  }
  place_rgb();
  for (uint32_t i = 0; i < p.pictures; ++i) {
    place_picture(l.picture[i], l.luma_bytes, l.chroma_bytes, false);
    if (scale != 0) place_picture(l.pre_picture[i], l.pre_luma_bytes, l.pre_chroma_bytes, false);
  }
  l.dpb_bytes = offset;

  offset = 0;
  if (l.has_search_map) {
    l.search_map = offset;
    offset += l.search_map_bytes;
  }
  auto place_metadata = [&](EncodePicture& picture) {
    picture.metadata = offset;
    uint64_t inner = kEncodeMetadataPerPicture;
    if (b_frames) {
      picture.colocated = inner;
      inner += l.colocated_bytes;
    }
    if (av1) {
      picture.av1_cdf = inner;
      inner += kEncodeAv1CdfBytes;
      picture.av1_cdef = inner;
      inner += kEncodeAv1CdefBytes;
    }
    offset += align_up(inner, A);
  };
  for (uint32_t i = 0; i < p.pictures; ++i) {
    place_metadata(l.picture[i]);
    if (scale != 0) place_metadata(l.pre_picture[i]);
  }
  l.metadata_bytes = offset;
  *out = l;
  return true;
}

}  // namespace hardware::amd_video
