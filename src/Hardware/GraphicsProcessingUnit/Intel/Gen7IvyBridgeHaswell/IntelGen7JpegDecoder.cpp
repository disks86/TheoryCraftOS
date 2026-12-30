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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7JpegDecoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

IntelGen7JpegDecoder::IntelGen7JpegDecoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config)
    : owner_(engine), engine_(*engine.get()), config_(config), cpu_decoder_(engine->allocator()), i420_(engine->allocator()),
      out_(engine->allocator()) {}

IntelGen7JpegDecoder::~IntelGen7JpegDecoder() { release_buffers(); }

bool IntelGen7JpegDecoder::prepare() {
  if (!config_.codec_config.empty() || !engine_.usable()) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

void IntelGen7JpegDecoder::release_buffers() {
  Gen7VideoBuffer* buffers[] = {&surface_, &bitstream_, &batch_, &wa_surface_, &wa_slice_, &wa_intra_, &wa_bsd_mpc_, &wa_mpr_};
  for (Gen7VideoBuffer* b : buffers) engine_.release(*b);
}

// Step 2's buffers: the 16x16 NV12 surface, the slice buffer holding the fixed slice, the three row stores.
Gen7VideoFailure IntelGen7JpegDecoder::prepare_workaround() {
  if (wa_mpr_.valid()) return Gen7VideoFailure::None;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!gen7_nv12_layout(16, 16, &wa_layout_)) [[unlikely]] return Gen7VideoFailure::Refused;
  if (!engine_.allocate(wa_surface_, wa_layout_.bytes, &f) || !engine_.allocate(wa_slice_, mfx::kTileBytes, &f) ||
      !engine_.allocate(wa_intra_, kJpegWorkaroundIntraRowBytes, &f) || !engine_.allocate(wa_bsd_mpc_, kJpegWorkaroundBsdMpcBytes, &f) ||
      !engine_.allocate(wa_mpr_, kJpegWorkaroundMprBytes, &f)) [[unlikely]] {
    Gen7VideoBuffer* buffers[] = {&wa_surface_, &wa_slice_, &wa_intra_, &wa_bsd_mpc_, &wa_mpr_};
    for (Gen7VideoBuffer* b : buffers) engine_.release(*b);
    return f;
  }
  (void)wa_slice_.view().first(kJpegWorkaroundSliceBytes).copy_from(ConstByteView(kJpegWorkaroundSlice, kJpegWorkaroundSliceBytes));
  wa_slice_.memory.clean();
  return Gen7VideoFailure::None;
}

namespace {

// One Y-tiled plane of the surface: row `row` of the plane starting at `first_row`.
struct TiledPlane {
  ConstByteView tiled;
  uint32_t pitch = 0, first_row = 0;
  bool swizzle = false;
  uint8_t at(uint32_t x, uint32_t row) const { return tiled[gen7_y_tile_offset(pitch, x, first_row + row, swizzle)]; }
  // `out.size()` bytes of row `row` from column 0, 16-byte tile columns at a time.
  void row(uint32_t row, ByteView out) const {
    for (uint64_t x = 0; x < out.size(); x += 16) {
      const uint64_t n = out.size() - x < 16 ? out.size() - x : 16;
      const uint64_t offset = gen7_y_tile_offset(pitch, uint32_t(x), first_row + row, swizzle);
      (void)out.subview(x, n).copy_from(tiled.subview(offset, n));
    }
  }
};

}  // namespace

// The planes into the I420 picture (the header says how the chroma is formed).
bool IntelGen7JpegDecoder::read_back(const Gen7JpegLayout& l) {
  const Gen7JpegPicture& p = picture_;
  if (!i420_.allocate({p.width, p.height, PixelFormat::I420})) [[unlikely]] return false;
  const VideoFormat& fmt = i420_.format();
  if (surface_.view().size() < l.bytes || p.width > l.width || p.height > l.height) [[unlikely]] return false;
  const ConstByteView tiled(surface_.view().data(), l.bytes);
  const bool swizzle = engine_.swizzle();
  const TiledPlane luma{tiled, l.pitch, 0, swizzle};
  const ByteView y = i420_.plane(0), u = i420_.plane(1), v = i420_.plane(2);
  const uint32_t ys = fmt.plane_stride(0), us = fmt.plane_stride(1), vs = fmt.plane_stride(2);
  for (uint32_t row = 0; row < p.height; ++row) luma.row(row, y.subview(uint64_t(row) * ys, p.width));
  const uint32_t cw = fmt.chroma_width(), ch = fmt.chroma_height();
  if (p.component_count == 1) {
    for (uint32_t row = 0; row < ch; ++row) {
      u.subview(uint64_t(row) * us, cw).fill(128);
      v.subview(uint64_t(row) * vs, cw).fill(128);
    }
    return true;
  }
  const TiledPlane cb{tiled, l.pitch, l.cb_row, swizzle}, cr{tiled, l.pitch, l.cr_row, swizzle};
  // Luma pixels per chroma sample across and down (2 or 4; 1 or 2).
  const uint32_t rx = p.max_h / p.components[1].h, ry = p.max_v / p.components[1].v;
  for (uint32_t cy = 0; cy < ch; ++cy) {
    const uint32_t y0 = 2u * cy, y1 = 2u * cy + 1u < p.height ? 2u * cy + 1u : p.height - 1u;
    for (uint32_t cx = 0; cx < cw; ++cx) {
      const uint32_t x0 = 2u * cx, x1 = 2u * cx + 1u < p.width ? 2u * cx + 1u : p.width - 1u;
      const uint32_t sb = cb.at(x0 / rx, y0 / ry) + cb.at(x1 / rx, y0 / ry) + cb.at(x0 / rx, y1 / ry) + cb.at(x1 / rx, y1 / ry);
      const uint32_t sr = cr.at(x0 / rx, y0 / ry) + cr.at(x1 / rx, y0 / ry) + cr.at(x0 / rx, y1 / ry) + cr.at(x1 / rx, y1 / ry);
      u[uint64_t(cy) * us + cx] = uint8_t((sb + 2u) / 4u);
      v[uint64_t(cy) * vs + cx] = uint8_t((sr + 2u) / 4u);
    }
  }
  return true;
}

Gen7VideoFailure IntelGen7JpegDecoder::decode_on_engine(ConstByteView file) {
  if (!engine_.usable()) [[unlikely]] return Gen7VideoFailure::NotReady;
  Gen7JpegLayout layout;
  if (!gen7_jpeg_layout(picture_, &layout)) [[unlikely]] return Gen7VideoFailure::Refused;
  if (const Gen7VideoFailure f = prepare_workaround(); f != Gen7VideoFailure::None) [[unlikely]] return f;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!engine_.ensure(surface_, layout.bytes, &f)) [[unlikely]] return f;
  if (file.size() > kVideoMaxBufferBytes - kBitstreamPadding) [[unlikely]] return Gen7VideoFailure::TooLarge;
  if (!engine_.ensure(bitstream_, file.size() + kBitstreamPadding, &f)) [[unlikely]] return f;
  const ByteView bits = bitstream_.view();
  (void)bits.first(file.size()).copy_from(file);
  bits.subview(file.size(), kBitstreamPadding).fill(0);

  const uint32_t n = picture_.component_count;
  JpegScan scan;
  scan.data_offset = picture_.scan_offset;
  scan.data_size = picture_.scan_size;
  scan.component_mask = n == 1 ? 1u : 7u;
  scan.mcu_count = picture_.mcu_count();
  scan.restart_interval = picture_.restart_interval;
  // Table ID 0 for the luma component, 1 for both chroma components (section 1).
  scan.dc_table[0] = scan.ac_table[0] = 0;
  scan.dc_table[1] = scan.ac_table[1] = scan.dc_table[2] = scan.ac_table[2] = 1;

  JpegDecodeJob job;
  job.form = engine_.form();
  JpegWorkaround& wa = job.workaround;
  wa.surface = gen7_nv12_surface(wa_layout_, wa_surface_.address);
  wa.slice = wa_slice_.address;
  wa.intra_row = wa_intra_.address;
  wa.bsd_mpc_row = wa_bsd_mpc_.address;
  wa.mpr_row = wa_mpr_.address;
  job.sampling = picture_.sampling;
  job.rotation = JpegRotation::None;
  job.width = picture_.width;
  job.height = picture_.height;
  job.output = gen7_jpeg_surface(layout, surface_.address);
  job.bitstream = bitstream_.address;
  for (uint32_t i = 0; i < n; ++i) job.quant[i] = picture_.quant[i];
  job.huffman[0] = &picture_.huffman[0];
  job.huffman[1] = n == 3 ? &picture_.huffman[1] : nullptr;
  job.scans = ArrayView<const JpegScan>(&scan, 1);
  const uint64_t dwords = jpeg_decode_dwords(job);
  if (dwords == 0) [[unlikely]] return Gen7VideoFailure::Refused;
  if (!engine_.ensure(batch_, (dwords + mfx::kBatchEndDwords) * 4u, &f)) [[unlikely]] return f;
  ArrayView<uint32_t> words;
  if (!batch_.view().try_cast<uint32_t>(&words)) [[unlikely]] return Gen7VideoFailure::Refused;
  intel_mem::IntelMemCommandWriter w{words};
  if (build_jpeg_decode(w, job) != MemStatus::Ok) [[unlikely]] return Gen7VideoFailure::Refused;

  bitstream_.memory.clean();
  if (const Gen7VideoFailure run = engine_.run(batch_, hang_); run != Gen7VideoFailure::None) [[unlikely]] return run;
  surface_.memory.invalidate();
  if (!read_back(layout)) [[unlikely]] return Gen7VideoFailure::OutOfMemory;
  return Gen7VideoFailure::None;
}

bool IntelGen7JpegDecoder::decode_on_cpu(ConstByteView file) {
  if (!cpu_decoder_.decode(file) || !i420_.allocate({cpu_decoder_.width(), cpu_decoder_.height(), PixelFormat::I420}) ||
      !cpu_decoder_.output(i420_)) [[unlikely]]
    return false;
  ++cpu_;
  return true;
}

SubmitResult IntelGen7JpegDecoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  last_parse_ = gen7_parse_jpeg(packet.data, &picture_);
  bool done = false;
  // A suspended or stopped engine is not tried (the CPU takes the picture, not counted as failed).
  if (last_parse_ == Gen7JpegParse::Ok && engine_.usable()) {
    last_failure_ = decode_on_engine(packet.data);
    if (last_failure_ == Gen7VideoFailure::None) {
      ++decoded_;
      done = true;
    } else {
      ++failed_;
    }
  }
  if (!done && !decode_on_cpu(packet.data)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  // The session's format (I420 is given out as it is).
  if (config_.output != PixelFormat::I420) {
    if (!out_.allocate({i420_.format().width, i420_.format().height, config_.output}) || !convert_frame(i420_.frame(), out_)) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  pts_ = packet.pts_us;
  pending_ = true;
  return SubmitResult::Accepted;
}

bool IntelGen7JpegDecoder::receive(VideoFrame* frame) {
  if (!pending_) return false;
  pending_ = false;
  *frame = config_.output == PixelFormat::I420 ? i420_.frame(pts_, true) : out_.frame(pts_, true);
  frame->limited_range = false;   // JPEG samples are full range
  ++stats_.frames;
  return true;
}

VideoFormat IntelGen7JpegDecoder::output_format() const {
  if (!i420_.valid()) return VideoFormat{};
  VideoFormat f = i420_.format();
  f.pixel_format = config_.output;
  return f;
}

}  // namespace hardware::intel_gen7
