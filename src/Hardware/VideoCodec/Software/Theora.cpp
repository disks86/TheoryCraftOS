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

// Theora decoding: a port of the decoder side of libtheora (BSD-3-Clause, Copyright (c) Xiph.Org Foundation and
// contributors). The original decoder files are in TheoraPort/ and stay close to upstream; this file reads the headers
// and frames, and copies the cropped picture out as I420.
#include "Hardware/VideoCodec/Software/Theora.hpp"
#include "Hardware/VideoCodec/Software/TheoraPort/port.hpp"
#include "Hardware/VideoCodec/Software/TheoraPort/codec.hpp"
#include "Hardware/VideoCodec/Software/TheoraPort/ocintrin.h"
#include "Hardware/VideoCodec/Software/TheoraPort/internal.h"
#include "Hardware/VideoCodec/Software/TheoraPort/huffman.h"
#include "Hardware/VideoCodec/Software/TheoraPort/quant.h"
#include "Hardware/VideoCodec/Software/TheoraPort/bitpack.h"
#include "Hardware/VideoCodec/Software/TheoraPort/huffdec.h"
#include "Hardware/VideoCodec/Software/TheoraPort/dequant.h"
#include "Hardware/VideoCodec/Software/TheoraPort/dct.h"
#include "Hardware/VideoCodec/Software/TheoraPort/state.h"
#include "Hardware/VideoCodec/Software/TheoraPort/decint.h"

#include "Hardware/VideoCodec/Software/TheoraPort/internal.c"
#include "Hardware/VideoCodec/Software/TheoraPort/fragment.c"
#include "Hardware/VideoCodec/Software/TheoraPort/quant.c"
#include "Hardware/VideoCodec/Software/TheoraPort/bitpack.c"
#include "Hardware/VideoCodec/Software/TheoraPort/dequant.c"
#include "Hardware/VideoCodec/Software/TheoraPort/huffdec.c"
#include "Hardware/VideoCodec/Software/TheoraPort/idct.c"
#include "Hardware/VideoCodec/Software/TheoraPort/state.c"
#include "Hardware/VideoCodec/Software/TheoraPort/decode.c"

namespace {

using theora_port::free_bytes;

uint32_t le32(const unsigned char* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

// Unpacks the identification header's fields (the caller has checked the 0x80 "theora" prefix).
int unpack_info(oc_pack_buf* opb, th_info* info) {
  long val;
  val = oc_pack_read(opb, 8);
  info->version_major = static_cast<unsigned char>(val);
  val = oc_pack_read(opb, 8);
  info->version_minor = static_cast<unsigned char>(val);
  val = oc_pack_read(opb, 8);
  info->version_subminor = static_cast<unsigned char>(val);
  if (info->version_major > TH_VERSION_MAJOR || (info->version_major == TH_VERSION_MAJOR && info->version_minor > TH_VERSION_MINOR)) return TH_EVERSION;
  val = oc_pack_read(opb, 16);
  info->frame_width = static_cast<ogg_uint32_t>(val) << 4;
  val = oc_pack_read(opb, 16);
  info->frame_height = static_cast<ogg_uint32_t>(val) << 4;
  val = oc_pack_read(opb, 24);
  info->pic_width = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 24);
  info->pic_height = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 8);
  info->pic_x = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 8);
  info->pic_y = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 32);
  info->fps_numerator = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 32);
  info->fps_denominator = static_cast<ogg_uint32_t>(val);
  if (info->frame_width == 0 || info->frame_height == 0 || info->pic_width + info->pic_x > info->frame_width ||
      info->pic_height + info->pic_y > info->frame_height || info->fps_numerator == 0 || info->fps_denominator == 0)
    return TH_EBADHEADER;
  info->pic_y = info->frame_height - info->pic_height - info->pic_y;
  val = oc_pack_read(opb, 24);
  info->aspect_numerator = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 24);
  info->aspect_denominator = static_cast<ogg_uint32_t>(val);
  val = oc_pack_read(opb, 8);
  info->colorspace = static_cast<th_colorspace>(val);
  val = oc_pack_read(opb, 24);
  info->target_bitrate = static_cast<int>(val);
  val = oc_pack_read(opb, 6);
  info->quality = static_cast<int>(val);
  val = oc_pack_read(opb, 5);
  info->keyframe_granule_shift = static_cast<int>(val);
  val = oc_pack_read(opb, 2);
  info->pixel_fmt = static_cast<th_pixel_fmt>(val);
  if (info->pixel_fmt == TH_PF_RSVD) return TH_EBADHEADER;
  val = oc_pack_read(opb, 3);
  if (val != 0 || oc_pack_bytes_left(opb) < 0) return TH_EBADHEADER;
  return 0;
}

}  // namespace

namespace hardware {

// The ported decoder state. Kept in its own class so the header only sees a UniquePointer.
class TheoraDecoder::Impl {
 public:
  explicit Impl(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~Impl() { clear(); }

  allocators::IAllocator& allocator_;
  th_info info = {};
  th_setup_info* setup = nullptr;
  th_dec_ctx* dec = nullptr;
  bool keyframe = true;

  void clear() {
    if (dec) {
      th_decode_free(dec);
      dec = nullptr;
    }
    if (setup) {
      oc_quant_params_clear(&setup->qinfo, &allocator_);
      oc_huff_trees_clear(setup->huff_tables, &allocator_);
      theora_port::free_bytes(&allocator_, setup);
      setup = nullptr;
    }
  }

  bool make_decoder() {
    if (dec) {
      th_decode_free(dec);
      dec = nullptr;
    }
    dec = th_decode_alloc(&info, setup);
    return dec != nullptr;
  }
};

TheoraDecoder::~TheoraDecoder() { impl_.reset(); }

bool TheoraDecoder::configure(ConstByteView config) {
  pending_ = false;
  impl_.reset();
  UniquePointer<Impl> next = UniquePointer<Impl>::make(allocator_, allocator_);
  if (!next) [[unlikely]] return false;

  // The configuration is the three header packets, each prefixed by a 4-byte little-endian length.
  const uint8_t* packets[3] = {nullptr, nullptr, nullptr};
  uint64_t sizes[3] = {0, 0, 0};
  uint64_t at = 0;
  for (int i = 0; i < 3; ++i) {
    if (config.size() - at < 4) [[unlikely]] return false;
    const uint64_t n = le32(config.data() + at);
    at += 4;
    if (n > config.size() - at) [[unlikely]] return false;
    packets[i] = config.data() + at;
    sizes[i] = n;
    at += n;
  }
  if (sizes[0] < 7 || sizes[1] < 7 || sizes[2] < 7) return false;
  if (!(packets[0][0] == 0x80 && __builtin_memcmp(packets[0] + 1, "theora", 6) == 0)) return false;
  if (!(packets[1][0] == 0x81 && __builtin_memcmp(packets[1] + 1, "theora", 6) == 0)) return false;
  if (!(packets[2][0] == 0x82 && __builtin_memcmp(packets[2] + 1, "theora", 6) == 0)) return false;

  oc_pack_buf opb = {};
  oc_pack_readinit(&opb, packets[0] + 7, static_cast<long>(sizes[0] - 7));
  opb.allocator = &allocator_;
  next->info.allocator = &allocator_;
  if (unpack_info(&opb, &next->info) != 0) return false;

  th_setup_info* setup = static_cast<th_setup_info*>(theora_port::calloc_bytes(&allocator_, 1, sizeof(th_setup_info)));
  if (!setup) [[unlikely]] return false;
  setup->allocator = &allocator_;
  next->setup = setup;
  oc_pack_readinit(&opb, packets[2] + 7, static_cast<long>(sizes[2] - 7));
  opb.allocator = &allocator_;
  int ret = oc_quant_params_unpack(&opb, &setup->qinfo);
  if (ret >= 0) ret = oc_huff_trees_unpack(&opb, setup->huff_tables);
  if (ret < 0) {
    next->clear();
    return false;
  }
  if (!next->make_decoder()) {
    next->clear();
    return false;
  }
  format_ = VideoFormat{next->info.pic_width, next->info.pic_height, PixelFormat::I420};
  if (!format_.valid()) {
    next->clear();
    return false;
  }
  impl_ = static_cast<UniquePointer<Impl>&&>(next);
  return true;
}

bool TheoraDecoder::decode(ConstByteView packet, int64_t pts_us) {
  if (!impl_ || !impl_->dec) [[unlikely]] return false;
  pending_ = false;
  ogg_packet op = {};
  op.packet = packet.data();
  op.bytes = static_cast<long>(packet.size());
  op.b_o_s = 0;
  op.e_o_s = 0;
  op.granulepos = -1;
  op.packetno = 0;
  ogg_int64_t granpos = 0;
  const int ret = th_decode_packetin(impl_->dec, &op, &granpos);
  if (ret < 0) return false;
  impl_->keyframe = packet.size() > 0 && !(packet[0] & 0x80) && (packet[0] & 0x40) == 0;
  if (ret == TH_DUPFRAME) return true;  // no new picture; the previous one stays
  pts_ = pts_us;
  pending_ = true;
  return true;
}

bool TheoraDecoder::receive(VideoFrame* frame) {
  if (!impl_ || !impl_->dec || !pending_) return false;
  pending_ = false;
  th_ycbcr_buffer yuv = {};
  if (th_decode_ycbcr_out(impl_->dec, yuv) != 0) [[unlikely]] return false;
  if (!out_.allocate(format_)) [[unlikely]] return false;
  const th_info& info = impl_->info;
  const uint32_t w = format_.width, h = format_.height;
  const uint32_t cw = format_.chroma_width(), ch = format_.chroma_height();
  ByteView py = out_.plane(0), pu = out_.plane(1), pv = out_.plane(2);
  const unsigned char* sy = yuv[0].data;
  const unsigned char* su = yuv[1].data;
  const unsigned char* sv = yuv[2].data;
  const int ystride = yuv[0].stride, cstride = yuv[1].stride;
  const bool hdec = !(info.pixel_fmt & 1), vdec = !(info.pixel_fmt & 2);
  const uint32_t px = hdec ? (info.pic_x >> 1) : info.pic_x;
  const uint32_t py0 = vdec ? (info.pic_y >> 1) : info.pic_y;
  const uint32_t sw = static_cast<uint32_t>(yuv[1].width), sh = static_cast<uint32_t>(yuv[1].height);
  for (uint32_t row = 0; row < h; ++row) {
    ByteView dst = py.subview(uint64_t{row} * w, w);
    const unsigned char* src = sy + int64_t{info.pic_y + row} * ystride + info.pic_x;
    for (uint32_t x = 0; x < w; ++x) dst[x] = src[x];
  }
  for (uint32_t row = 0; row < ch; ++row) {
    ByteView du = pu.subview(uint64_t{row} * cw, cw);
    ByteView dv = pv.subview(uint64_t{row} * cw, cw);
    for (uint32_t x = 0; x < cw; ++x) {
      uint32_t u = 0, v = 0, n = 0;
      for (uint32_t dy = 0; dy < (vdec ? 1u : 2u); ++dy) {
        const uint32_t ry = py0 + (vdec ? row : row * 2 + dy);
        if (ry >= sh) continue;
        for (uint32_t dx = 0; dx < (hdec ? 1u : 2u); ++dx) {
          const uint32_t rx = px + (hdec ? x : x * 2 + dx);
          if (rx >= sw) continue;
          u += su[int64_t{ry} * cstride + rx];
          v += sv[int64_t{ry} * cstride + rx];
          ++n;
        }
      }
      if (n == 0) n = 1;
      du[x] = static_cast<uint8_t>((u + n / 2) / n);
      dv[x] = static_cast<uint8_t>((v + n / 2) / n);
    }
  }
  *frame = out_.frame(pts_, impl_->keyframe);
  frame->limited_range = true;
  return true;
}

void TheoraDecoder::reset() {
  pending_ = false;
  if (impl_) static_cast<void>(impl_->make_decoder());
}

}  // namespace hardware
