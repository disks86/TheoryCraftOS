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

// The video command protocol builders of NvFermiVp (NVC0Fermi.Video.md with NVE0Kepler.Video.md 3-8). Every expected value below was
// worked out by hand from the documents' formulas and tables, not from the code:
//  - generations and limits per chip; the buffer layout of a 1080p H.264 stream with 4 references and a 576p MPEG-2 stream (slot stride,
//    plane offsets, temporary area, intermediate sizes, growth of the bitstream buffer) and every refusal;
//  - the VP4 microcode check (the trailing run, the per-codec marker and split, every refused file);
//  - the channel setup and fence check streams; the BSP, VP and PPP submissions of each codec with and without a semaphore (slice
//    counts above 4095, the null slot and repeated references, the VP4 microcode words); the picture parameter bytes of the three codecs;
//  - the bitstream with its start codes, end sequence and stream parameters, and the status area;
//  - truncated buffers, bad addresses and short outputs.
#include <string.h>
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVp.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;

namespace {

struct M {
  uint8_t subchannel;
  uint32_t method, value;
};

std::vector<NvFermiPushMethod> g_out(64);

ArrayView<NvFermiPushMethod> out_view(uint32_t n = 64) {
  g_out.assign(64, NvFermiPushMethod{});
  return ArrayView<NvFermiPushMethod>(g_out.data(), n);
}

bool same(uint32_t count, const std::vector<M>& want) {
  bool ok = count == want.size();
  for (uint32_t i = 0; ok && i < count; ++i) {
    ok = g_out[i].subchannel == want[i].subchannel && g_out[i].method == want[i].method && g_out[i].value == want[i].value;
    if (!ok) {
      printf("  method %u: got %u/0x%04x=0x%08x want %u/0x%04x=0x%08x\n", i, g_out[i].subchannel, g_out[i].method, g_out[i].value,
             want[i].subchannel, want[i].method, want[i].value);
    }
  }
  if (count != want.size()) printf("  %u methods, want %zu\n", count, want.size());
  return ok;
}

uint32_t rd32(const std::vector<uint8_t>& b, uint64_t at) {
  return uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24;
}
uint32_t rd16(const std::vector<uint8_t>& b, uint64_t at) { return uint32_t{b[at]} | uint32_t{b[at + 1]} << 8; }
void wr32(std::vector<uint8_t>& b, uint64_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
ByteView view(std::vector<uint8_t>& b) { return ByteView(b.data(), b.size()); }

NvFermiVpLayout h264_1080p() {
  NvFermiVpLayout l;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 1920, 1080, 4, &l) == NvFermiStatus::Ok);
  return l;
}
NvFermiVpLayout mpeg2_576p() {
  NvFermiVpLayout l;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Mpeg2, 720, 576, 2, &l) == NvFermiStatus::Ok);
  return l;
}

void generations_and_limits() {
  for (uint16_t c : {0xc0, 0xc1, 0xc3, 0xc4, 0xc8, 0xce, 0xcf}) CHECK(nvf_vp_generation(c) == NvFermiVideo::Vp4);
  for (uint16_t c : {0xd7, 0xd9}) CHECK(nvf_vp_generation(c) == NvFermiVideo::Vp5);
  // The chip table agrees.
  CHECK(nvfermitest::chip(0xcf).video == NvFermiVideo::Vp4);
  CHECK(nvfermitest::chip(0xd7).video == NvFermiVideo::Vp5);
  NvFermiVpLimits l = nvf_vp_limits(NvFermiVideo::Vp4, NvFermiVpCodec::Mpeg2);
  CHECK(l.max_width == 2048 && l.max_height == 2048 && l.max_macroblocks == 8192);
  l = nvf_vp_limits(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1);
  CHECK(l.max_width == 2048 && l.max_height == 2048 && l.max_macroblocks == 8190);
  l = nvf_vp_limits(NvFermiVideo::Vp5, NvFermiVpCodec::Mpeg1);
  CHECK(l.max_width == 4032 && l.max_height == 4048 && l.max_macroblocks == 65536);
  l = nvf_vp_limits(NvFermiVideo::Vp5, NvFermiVpCodec::H264);
  CHECK(l.max_width == 4032 && l.max_height == 4080 && l.max_macroblocks == 65536);
  l = nvf_vp_limits(NvFermiVideo::Vp5, NvFermiVpCodec::Vc1);
  CHECK(l.max_width == 2048 && l.max_macroblocks == 8190);
}

void layouts() {
  const NvFermiVpLayout h = h264_1080p();
  CHECK(h.mb_w == 120 && h.mb_h == 68);
  CHECK(h.ref_stride == 3133440);                     // 120*16*(34*32 + 1088/2)
  CHECK(h.y2 == 4080 && h.cbcr == 8160 && h.cbcr2 == 10200);
  CHECK(h.tmp_stride == 1566720);                     // 16*60*1088*3/2
  CHECK(h.tmp_bytes == 1566720ull * 5);
  CHECK(h.tmp_offset() == 3133440ull * 6);
  CHECK(h.ref_bytes == 26634240);
  CHECK(h.null_slot() == 5 && h.slot_offset(2) == 3133440ull * 2);
  CHECK(h.bucket_size == 360 && !h.bitplane);
  CHECK(h.bitstream_bytes == (1u << 20) && h.inter_bytes == (4u << 20));

  const NvFermiVpLayout m = mpeg2_576p();
  CHECK(m.mb_w == 45 && m.mb_h == 36);
  CHECK(m.ref_stride == 622080 && m.y2 == 810 && m.cbcr == 1620 && m.cbcr2 == 2025);
  CHECK(m.tmp_bytes == 0 && m.ref_bytes == 622080ull * 4 && m.bucket_size == 0 && m.bitplane);

  NvFermiVpLayout v;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1, 1280, 720, 2, &v) == NvFermiStatus::Ok);
  CHECK(v.tmp_bytes == 45ull * 16 * 80 * 16 && v.bucket_size == 240 && v.bitplane);
  // align(1280*720*2, 4 MiB) is 4 MiB.
  CHECK(v.inter_bytes == (4u << 20));
  CHECK(nvf_vp_layout(NvFermiVideo::Vp5, NvFermiVpCodec::H264, 4032, 2048, 16, &v) == NvFermiStatus::Ok);
  CHECK(v.inter_bytes == (16u << 20));   // 4032*2048*2 rounded up to 4 MiB

  // Refusals: sizes, macroblocks, MPEG width, references.
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 0, 16, 1, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 16, 0, 1, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 2064, 16, 1, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp5, NvFermiVpCodec::H264, 2064, 16, 1, &v) == NvFermiStatus::Ok);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp5, NvFermiVpCodec::H264, 4032, 4096, 1, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1, 2048, 2048, 2, &v) == NvFermiStatus::BadArgument);  // 16384 > 8190
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Mpeg2, 722, 576, 2, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Mpeg2, 720, 576, 3, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 720, 576, 17, &v) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 720, 576, 0, &v) == NvFermiStatus::BadArgument);
}

void sizes() {
  // The bitstream buffer grows in 1 MiB steps when the frame plus 256 spare bytes does not fit.
  const uint64_t fits = (1u << 20) - 0x700 - 16 - 0x100;
  CHECK(nvf_vp_bitstream_size_for(1u << 20, fits) == (1u << 20));
  CHECK(nvf_vp_bitstream_size_for(1u << 20, fits + 1) == (2u << 20));
  CHECK(nvf_vp_bitstream_size_for(3u << 20, 0x100000) == (3u << 20));
  CHECK(nvf_vp_bitstream_size_for(1u << 20, 0xffffff - 16) == (17u << 20));
  CHECK(nvf_vp_bitstream_size_for(1u << 20, 0xffffff - 15) == 0);   // the 24-bit length field
  CHECK(nvf_vp_inter_size_for(4u << 20, 2u << 20) == (8u << 20));
  CHECK(nvf_vp_inter_size_for(16u << 20, 2u << 20) == (16u << 20));

  const NvFermiVpLayout h = h264_1080p();
  NvFermiVpFrameSizes s;
  CHECK(nvf_vp_frame_sizes(h, h.inter_bytes, 3, &s) == NvFermiStatus::Ok);
  CHECK(s.slice_size == 6 && s.bucket_size == 360 && s.ring_size == 16384 - 366);
  CHECK(nvf_vp_frame_sizes(h, 8u << 20, 0x1fff, &s) == NvFermiStatus::Ok && s.slice_size == 0x3ffe && s.ring_size == 32768 - 0x3ffe - 360);
  CHECK(nvf_vp_frame_sizes(h, h.inter_bytes, 0x1fff, &s) == NvFermiStatus::BadArgument);   // the records fill the 4 MiB buffer
  CHECK(nvf_vp_frame_sizes(h, h.inter_bytes, 0x2000, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_frame_sizes(h, h.inter_bytes, 0, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_frame_sizes(h, 0x100 * 366, 3, &s) == NvFermiStatus::BadArgument);   // no ring left
  CHECK(nvf_vp_frame_sizes(h, 0x100 * 367, 3, &s) == NvFermiStatus::Ok && s.ring_size == 1);
  CHECK(nvf_vp_frame_sizes(h, 1ull << 32, 3, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_frame_sizes(h, (4u << 20) + 4, 3, &s) == NvFermiStatus::BadArgument);
  const NvFermiVpLayout m = mpeg2_576p();
  CHECK(nvf_vp_frame_sizes(m, m.inter_bytes, 1, &s) == NvFermiStatus::Ok && s.slice_size == 2 && s.ring_size == 16382);
  CHECK(nvf_vp_frame_sizes(m, m.inter_bytes, 2, &s) == NvFermiStatus::BadArgument);   // one slice record outside H.264
}

void ucode() {
  CHECK(strcmp(nvf_vp_ucode_name(NvFermiVpCodec::Mpeg1), "nouveau/vuc-mpeg12-0") == 0);
  CHECK(strcmp(nvf_vp_ucode_name(NvFermiVpCodec::Mpeg2), "nouveau/vuc-mpeg12-0") == 0);
  CHECK(strcmp(nvf_vp_ucode_name(NvFermiVpCodec::Vc1), "nouveau/vuc-vc1-0") == 0);
  CHECK(strcmp(nvf_vp_ucode_name(NvFermiVpCodec::H264), "nouveau/vuc-h264-0") == 0);
  // 0x500 bytes: distinct words up to 0x4e0, then a run of 8 equal words.
  auto make = [](uint32_t size, uint32_t length) {
    std::vector<uint8_t> f(size);
    for (uint32_t at = 0; at < length; at += 4) wr32(f, at, 0x1000 + at);
    for (uint32_t at = length; at < size; at += 4) wr32(f, at, 0xdeadbeef);
    return f;
  };
  uint32_t sizes = 0;
  std::vector<uint8_t> f = make(0x500, 0x4e0);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::Ok);
  CHECK(sizes == (0x2e0u << 16 | 0x200));
  // The word before the run may equal nothing else: a run of one (the last word alone) is stripped too.
  f = make(0x500, 0x4fc);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);  // L = 0x4fc
  f = make(0x500, 0x4ac);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Vc1, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::Ok);
  CHECK(sizes == (0x3acu << 16 | 0x100));
  f = make(0x600, 0x570);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::H264, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::Ok);
  CHECK(sizes == (0x370u << 16 | 0x200));
  // The wrong codec's marker.
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Vc1, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);
  // L at or below the split: 0x370 itself ends in 0x70 but leaves no second part.
  f = make(0x400, 0x370);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::H264, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);
  // Sizes: 1000 bytes or less, 0x4000 or more, not a multiple of 256.
  f = make(0x300, 0x2e0);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);
  f = make(0x4000, 0x3fe0);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);
  f = make(0x3f00, 0x3ee0);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::Ok);
  f = make(0x510, 0x4e0);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);
  // One word repeated over the whole file.
  f.assign(0x500, 0x5a);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(f.data(), f.size()), &sizes) == NvFermiStatus::NoFirmware);
  CHECK(nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(), &sizes) == NvFermiStatus::BadArgument);
  // Bit flips of a good file: the check either accepts it with the same split or refuses it, never reads outside.
  f = make(0x500, 0x4e0);
  for (uint32_t bit = 0; bit < 0x500 * 8; bit += 37) {
    std::vector<uint8_t> g = f;
    g[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const NvFermiStatus st = nvf_vp_ucode_check(NvFermiVpCodec::Mpeg2, ConstByteView(g.data(), g.size()), &sizes);
    CHECK(st == NvFermiStatus::NoFirmware || (st == NvFermiStatus::Ok && (sizes >> 16) == 0x2e0));
  }
}

void setup_and_fence() {
  uint32_t n = 0;
  CHECK(nvf_vp_setup_methods(NvFermiVpCodec::Vc1, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{5, 0x0000, 0x000390b1}, {6, 0x0000, 0x000190b2}, {7, 0x0000, 0x000290b3},
                 {5, 0x0200, 2}, {5, 0x0204, 0}, {6, 0x0200, 2}, {6, 0x0204, 0}, {7, 0x0200, 2}, {7, 0x0204, 0}}));
  CHECK(n == kNvfVpSetupMethods);
  CHECK(nvf_vp_setup_methods(NvFermiVpCodec::Mpeg1, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(g_out[3].value == 1 && g_out[5].value == 1 && g_out[7].value == 3);
  CHECK(nvf_vp_setup_methods(NvFermiVpCodec::H264, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(g_out[3].value == 3 && g_out[5].value == 3 && g_out[7].value == 3);
  CHECK(nvf_vp_setup_methods(NvFermiVpCodec::H264, out_view(8), &n) == NvFermiStatus::NoSpace);

  CHECK(nvf_vp_fence_check_methods(0x12'3456'7800ull, 9, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{5, 0x240, 0x12}, {5, 0x244, 0x34567800}, {5, 0x248, 9}, {5, 0x304, 0},
                 {6, 0x240, 0x12}, {6, 0x244, 0x34567810}, {6, 0x248, 9}, {6, 0x304, 0},
                 {7, 0x240, 0x12}, {7, 0x244, 0x34567820}, {7, 0x248, 9}, {7, 0x304, 0}}));
  CHECK(n == kNvfVpFenceCheckMethods);
  CHECK(nvf_vp_fence_check_methods(0x1008, 9, out_view(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_fence_check_methods((1ull << 40) - 0x20, 9, out_view(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_fence_check_methods(0x1000, 9, out_view(11), &n) == NvFermiStatus::NoSpace);
}

NvFermiVpFrame frame_for(const NvFermiVpLayout& l, uint32_t slices) {
  NvFermiVpFrame f;
  f.layout = &l;
  CHECK(nvf_vp_frame_sizes(l, l.inter_bytes, slices, &f.sizes) == NvFermiStatus::Ok);
  f.sequence = 0x21;
  f.bitstream_va = 0x100000;
  f.inter_va = 0x400000;
  f.bitplane_va = 0x800000;
  f.ref_va = 0x2000000;
  return f;
}

void bsp() {
  const NvFermiVpLayout m = mpeg2_576p();
  NvFermiVpFrame f = frame_for(m, 1);
  uint32_t n = 0;
  CHECK(nvf_vp_bsp_methods(f, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{5, 0x700, 0x20011}, {5, 0x704, 0x1001}, {5, 0x708, 0x1007}, {5, 0x70c, 0x1005}, {5, 0x710, 0x21},
                 {5, 0x400, 0x1000}, {5, 0x404, 0x4000}, {5, 0x408, 0x4002}, {5, 0x40c, 16382u << 8}, {5, 0x410, 0x8000},
                 {5, 0x414, 0x400}, {5, 0x300, 0}}));
  // MPEG-1 and VC-1 stream types.
  NvFermiVpLayout m1;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Mpeg1, 352, 288, 2, &m1) == NvFermiStatus::Ok);
  CHECK(nvf_vp_bsp_command(NvFermiVpCodec::Mpeg1, 1) == 0x20010);
  CHECK(nvf_vp_bsp_command(NvFermiVpCodec::Vc1, 1) == 0x20012);

  const NvFermiVpLayout h = h264_1080p();
  f = frame_for(h, 3);
  NvFermiVpSemaphore sem{true, 0x55'0000'1004ull, 0xabc};
  CHECK(nvf_vp_bsp_methods(f, sem, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{5, 0x700, 0x20033}, {5, 0x704, 0x1001}, {5, 0x708, 0x1007}, {5, 0x70c, 0x1005}, {5, 0x710, 0x21},
                 {5, 0x400, 0x1000}, {5, 0x404, 0x4000}, {5, 0x408, 0x600}, {5, 0x40c, 0x416e}, {5, 0x410, 16018u << 8},
                 {5, 0x414, 0x4006}, {5, 0x418, 360u << 8}, {5, 0x41c, 0}, {5, 0x240, 0x55}, {5, 0x244, 0x1004},
                 {5, 0x248, 0xabc}, {5, 0x300, 1}}));
  CHECK(n <= kNvfVpBspMaxMethods);
  // 4097 slices: bit 12 of the count in bit 20.
  CHECK(nvf_vp_bsp_command(NvFermiVpCodec::H264, 4097) == 0x120013);
  CHECK(nvf_vp_bsp_command(NvFermiVpCodec::H264, 0x1fff) == (3u | 0xfffu << 4 | 1u << 17 | 1u << 20));

  // Refusals.
  NvFermiVpFrame bad = f;
  bad.bitstream_va = 0x100080;
  CHECK(nvf_vp_bsp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.inter_va = 1ull << 40;
  CHECK(nvf_vp_bsp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.layout = nullptr;
  CHECK(nvf_vp_bsp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.sizes.slice_count = 0x2000;
  CHECK(nvf_vp_bsp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_bsp_methods(f, NvFermiVpSemaphore{true, 0x1002, 1}, out_view(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_bsp_methods(f, sem, out_view(16), &n) == NvFermiStatus::NoSpace);
  NvFermiVpFrame mf = frame_for(m, 1);
  mf.bitplane_va = 0x10;
  CHECK(nvf_vp_bsp_methods(mf, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  mf = frame_for(m, 1), mf.sizes.slice_count = 2;
  CHECK(nvf_vp_bsp_methods(mf, {}, out_view(), &n) == NvFermiStatus::Ok);   // the count fits 12 bits; frame_sizes is where one slice is enforced
  mf.sizes.slice_count = 0x1000;
  CHECK(nvf_vp_bsp_methods(mf, {}, out_view(), &n) == NvFermiStatus::BadArgument);
}

void vp() {
  const NvFermiVpLayout h = h264_1080p();
  NvFermiVpFrame f = frame_for(h, 3);
  f.target_slot = 2;
  f.ref_slots[0] = 0;
  f.ref_slots[2] = 3;
  uint32_t n = 0;
  CHECK(nvf_vp_vp_methods(f, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{6, 0x700, 0x1113}, {6, 0x704, 0x21}, {6, 0x708, 0}, {6, 0x70c, 0}, {6, 0x710, 0x1002}, {6, 0x714, 0x4000},
                 {6, 0x718, 0x416e}, {6, 0x71c, 0x31ee0}, {6, 0x720, 0x4006}, {6, 0x724, 0x1005}, {6, 0x728, 0},
                 {6, 0x72c, 0x25fa0}, {6, 0x730, 0x20000}, {6, 0x734, 0x20000}, {6, 0x400, 0x28f70}, {6, 0x404, 0x28f70},
                 {6, 0x438, 3}, {6, 0x300, 0}}));
  // No reference: every one is the null slot (slot 5).
  NvFermiVpFrame none = frame_for(h, 1);
  CHECK(nvf_vp_vp_methods(none, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(g_out[11].method == 0x72c && g_out[11].value == 0x20000);
  CHECK(g_out[12].value == 0x2ef10 && g_out[13].value == 0x2ef10 && g_out[14].value == 0x2ef10 && g_out[15].value == 0x2ef10);
  CHECK(g_out[16].method == 0x438 && g_out[16].value == 1);
  // 16 references: the extra methods run to 0x0434.
  NvFermiVpLayout h16;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::H264, 320, 240, 16, &h16) == NvFermiStatus::Ok);
  NvFermiVpFrame f16 = frame_for(h16, 1);
  for (uint32_t r = 0; r < 16; ++r) f16.ref_slots[r] = static_cast<uint8_t>(r);
  NvFermiVpSemaphore sem{true, 0x2000, 5};
  CHECK(nvf_vp_vp_methods(f16, sem, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(n == kNvfVpVpMaxMethods);
  CHECK(g_out[27].method == 0x0434 && g_out[27].value == 0x20000 + 15 * static_cast<uint32_t>(h16.ref_stride >> 8));
  CHECK(g_out[28].method == 0x438 && g_out[29].method == 0x240 && g_out[31].value == 5 && g_out[32].method == 0x300 &&
        g_out[32].value == 1);
  CHECK(nvf_vp_vp_methods(f16, sem, out_view(32), &n) == NvFermiStatus::NoSpace);

  // MPEG-2 with the VP4 microcode words: no bucket methods, two references.
  const NvFermiVpLayout m = mpeg2_576p();
  NvFermiVpFrame mf = frame_for(m, 1);
  mf.target_slot = 2;
  mf.ref_slots[0] = 0;
  mf.ref_slots[1] = 1;
  mf.ucode_sizes = 0x02e00200;
  mf.ucode_va = 0x3000000;
  CHECK(nvf_vp_vp_methods(mf, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{6, 0x700, 0x1011}, {6, 0x704, 0x21}, {6, 0x708, 0}, {6, 0x70c, 0x02e00200}, {6, 0x710, 0x1002},
                 {6, 0x714, 0x4000}, {6, 0x718, 0x4002}, {6, 0x724, 0x1005}, {6, 0x728, 0x30000},
                 {6, 0x72c, 0x20000 + 2 * 2430}, {6, 0x730, 0x20000}, {6, 0x734, 0x20000 + 2430}, {6, 0x300, 0}}));
  // A backward reference alone: the forward slot repeats nothing before it and gets the null slot.
  mf.ref_slots[0] = 0xff;
  CHECK(nvf_vp_vp_methods(mf, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(g_out[10].value == 0x20000 + 3 * 2430 && g_out[11].value == 0x20000 + 2430);
  CHECK(nvf_vp_vp_command(NvFermiVpCodec::Mpeg1, false) == 0x1010);
  CHECK(nvf_vp_vp_command(NvFermiVpCodec::Mpeg2, true) == 0x1111);
  CHECK(nvf_vp_vp_command(NvFermiVpCodec::Vc1, false) == 0x12);

  // VC-1: simple profile refused, main has the bucket methods.
  NvFermiVpLayout v;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1, 1280, 720, 2, &v) == NvFermiStatus::Ok);
  NvFermiVpFrame vf = frame_for(v, 1);
  vf.vc1_profile = 0;
  CHECK(nvf_vp_vp_methods(vf, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  vf.vc1_profile = 2;
  CHECK(nvf_vp_vp_methods(vf, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(g_out[0].value == 0x12 && g_out[7].method == 0x71c && g_out[7].value == 0x20000 + static_cast<uint32_t>(v.tmp_offset() >> 8));
  CHECK(g_out[8].method == 0x720 && g_out[8].value == 0x4000 + 2);

  // Refusals: slots, addresses.
  NvFermiVpFrame bad = f;
  bad.target_slot = 5;
  CHECK(nvf_vp_vp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.ref_slots[1] = 7;
  CHECK(nvf_vp_vp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.ref_slots[6] = 9;   // beyond max_references entries: ignored
  CHECK(nvf_vp_vp_methods(bad, {}, out_view(), &n) == NvFermiStatus::Ok);
  bad = f, bad.ref_va = 0xffff'ff00'0000ull;
  CHECK(nvf_vp_vp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.ref_va = 0xff'ffff'0000ull;   // aligned, but the slots run past the 32-bit field
  CHECK(nvf_vp_vp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  bad = f, bad.ucode_va = 0x80;
  CHECK(nvf_vp_vp_methods(bad, {}, out_view(), &n) == NvFermiStatus::BadArgument);
}

void ppp() {
  const NvFermiVpLayout h = h264_1080p();
  NvFermiVpFrame f = frame_for(h, 1);
  f.target_slot = 2;
  NvFermiVpOutputLayout ol;
  CHECK(nvf_vp_output_layout(1920, 1080, &ol) == NvFermiStatus::Ok);
  CHECK(ol.luma_pitch == 1920 && ol.luma_rows == 544 && ol.chroma_pitch == 1920 && ol.chroma_rows == 272);
  CHECK(ol.luma_layer == 1920ull * 544 && ol.chroma_layer == 1920ull * 272);
  NvFermiVpOutput o{1920, 1080, 0x4000000, 0x5000000, 2 * ol.luma_layer, 2 * ol.chroma_layer};
  uint32_t n = 0;
  CHECK(nvf_vp_ppp_methods(f, o, 0, {}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(same(n, {{7, 0x700, 0x78781413}, {7, 0x704, 0x78784478}, {7, 0x708, 0x25fa0}, {7, 0x70c, 0x26f90}, {7, 0x710, 0x27f80},
                 {7, 0x714, 0x28778}, {7, 0x718, 0x40000}, {7, 0x71c, 0x40ff0}, {7, 0x720, 0x50000}, {7, 0x724, 0x507f8},
                 {7, 0x734, 0x21}, {7, 0x738, 0x10}, {7, 0x300, 0}}));
  // VC-1: PQUANT << 11 and the mode; with a semaphore.
  NvFermiVpLayout v;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1, 1280, 720, 2, &v) == NvFermiStatus::Ok);
  NvFermiVpFrame vf = frame_for(v, 1);
  NvFermiVpOutputLayout vl;
  CHECK(nvf_vp_output_layout(1280, 720, &vl) == NvFermiStatus::Ok);
  NvFermiVpOutput vo{1280, 720, 0x4000000, 0x5000000, 2 * vl.luma_layer, 2 * vl.chroma_layer};
  CHECK(nvf_vp_ppp_methods(vf, vo, 13, NvFermiVpSemaphore{true, 0x10'0000'2000ull, 77}, out_view(), &n) == NvFermiStatus::Ok);
  CHECK(n == kNvfVpPppMaxMethods);
  CHECK(g_out[0].value == (0x50u << 24 | 0x50u << 16 | 0x1412) && g_out[10].method == 0x400 && g_out[10].value == 13u << 11);
  CHECK(g_out[13].method == 0x240 && g_out[13].value == 0x10 && g_out[15].value == 77 && g_out[16].value == 1);
  CHECK(nvf_vp_ppp_methods(vf, vo, 13, {}, out_view(13), &n) == NvFermiStatus::NoSpace);
  // MPEG modes.
  const NvFermiVpLayout m = mpeg2_576p();
  NvFermiVpFrame mf = frame_for(m, 1);
  NvFermiVpOutputLayout ml;
  CHECK(nvf_vp_output_layout(720, 576, &ml) == NvFermiStatus::Ok);
  CHECK(ml.luma_pitch == 768 && ml.luma_rows == 288 && ml.chroma_pitch == 768 && ml.chroma_rows == 144);
  NvFermiVpOutput mo{720, 576, 0x4000000, 0x5000000, 2 * ml.luma_layer, 2 * ml.chroma_layer};
  CHECK(nvf_vp_ppp_methods(mf, mo, 0, {}, out_view(), &n) == NvFermiStatus::Ok && (g_out[0].value & 0xffff) == 0x1411);
  // Refusals: pquant, slot, odd surface sizes, a misaligned surface.
  CHECK(nvf_vp_ppp_methods(vf, vo, 32, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  NvFermiVpFrame bad = f;
  bad.target_slot = 5;
  CHECK(nvf_vp_ppp_methods(bad, o, 0, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  NvFermiVpOutput badout = o;
  badout.luma_bytes += 256;
  CHECK(nvf_vp_ppp_methods(f, badout, 0, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  badout = o, badout.chroma_va += 0x40;
  CHECK(nvf_vp_ppp_methods(f, badout, 0, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  badout = o, badout.width = 4096 + 16;
  CHECK(nvf_vp_ppp_methods(f, badout, 0, {}, out_view(), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_output_layout(0, 10, &ol) == NvFermiStatus::BadArgument);
}

void picture_parameters() {
  std::vector<uint8_t> buf(0x1000, 0xcc);
  const NvFermiVpLayout m = mpeg2_576p();
  NvFermiVpMpeg12Picture p;
  p.picture_structure = 1;
  p.picture_coding_type = 2;
  p.intra_dc_precision = 2;
  p.frame_pred_frame_dct = true;
  p.intra_vlc_format = true;
  p.alternate_scan = true;
  p.q_scale_type = true;
  p.top_field_first = true;
  p.f_code[0][0] = 3, p.f_code[0][1] = 2, p.f_code[1][0] = 15, p.f_code[1][1] = 15;
  for (uint32_t i = 0; i < 64; ++i) p.intra_matrix[i] = static_cast<uint8_t>(i + 1), p.non_intra_matrix[i] = static_cast<uint8_t>(100 + i);
  CHECK(nvf_vp_bsp_mpeg12(m, p, view(buf)) == NvFermiStatus::Ok);
  CHECK(rd16(buf, 0) == 720 && rd16(buf, 2) == 576 && buf[4] == 1 && buf[5] == 2 && buf[6] == 2 && buf[7] == 1 && buf[8] == 0 &&
        buf[9] == 1 && rd16(buf, 0xa) == 0);
  CHECK(buf[0xc] == 4 && buf[0xd] == 3 && buf[0xe] == 16 && buf[0xf] == 16 && buf[0x10] == 0 && buf[0xff] == 0 && buf[0x100] == 0xcc);
  NvFermiVpFrameSizes s;
  CHECK(nvf_vp_frame_sizes(m, m.inter_bytes, 1, &s) == NvFermiStatus::Ok);
  CHECK(nvf_vp_vp_mpeg12(m, s, p, view(buf)) == NvFermiStatus::Ok);
  const uint32_t b = 0x200;
  CHECK(rd16(buf, b + 0) == 45 && rd16(buf, b + 2) == 36 && rd32(buf, b + 4) == 720 && rd32(buf, b + 8) == 720);
  CHECK(rd32(buf, b + 0x0c) == 0 && rd32(buf, b + 0x10) == 810 && rd32(buf, b + 0x14) == 0 && rd32(buf, b + 0x18) == 1620 &&
        rd32(buf, b + 0x1c) == 2025 && rd32(buf, b + 0x20) == 1620);
  CHECK(rd32(buf, b + 0x24) == 0 && rd32(buf, b + 0x28) == 16382 && rd16(buf, b + 0x2e) == 1);
  // Structure 1 with top_field_first: 1 == 2 - 1, so the "second field" word is 1 (Kepler 6.2's formula).
  CHECK(rd16(buf, b + 0x30) == 1 && rd16(buf, b + 0x32) == 1 && rd16(buf, b + 0x3a) == 0);
  CHECK(rd32(buf, b + 0x3c) == 4 && rd32(buf, b + 0x40) == 3 && rd32(buf, b + 0x44) == 16 && rd32(buf, b + 0x48) == 16);
  CHECK(rd32(buf, b + 0x4c) == 2 && rd32(buf, b + 0x50) == 2 && rd32(buf, b + 0x54) == 1 && rd32(buf, b + 0x58) == 1);
  CHECK(buf[b + 0x64] == 1 && buf[b + 0xa3] == 64 && buf[b + 0xa4] == 100 && buf[b + 0xe3] == 163 && buf[b + 0x2ff] == 0);
  CHECK(buf[0x500] == 0xcc);
  // MPEG-1 forces structure 3; an I picture sets 0x3a; a frame is never a second field.
  NvFermiVpLayout m1;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Mpeg1, 352, 288, 2, &m1) == NvFermiStatus::Ok);
  p.picture_coding_type = 1;
  p.full_pel_forward = true;
  CHECK(nvf_vp_vp_mpeg12(m1, s, p, view(buf)) == NvFermiStatus::Ok);
  CHECK(rd16(buf, b + 0x32) == 3 && rd16(buf, b + 0x30) == 0 && rd16(buf, b + 0x3a) == 1 && rd32(buf, b + 0x5c) == 1);
  p.picture_structure = 4;
  CHECK(nvf_vp_bsp_mpeg12(m, p, view(buf)) == NvFermiStatus::BadArgument);
  p.picture_structure = 3, p.f_code[0][0] = 16;
  CHECK(nvf_vp_bsp_mpeg12(m, p, view(buf)) == NvFermiStatus::BadArgument);

  NvFermiVpLayout v;
  CHECK(nvf_vp_layout(NvFermiVideo::Vp4, NvFermiVpCodec::Vc1, 1280, 720, 2, &v) == NvFermiStatus::Ok);
  NvFermiVpVc1Picture c;
  c.profile = 2;
  c.interlace = true;
  c.psf = true;
  c.rangered = true;
  c.maxbframes = 7;
  c.dquant = 2;
  c.quantizer = 3;
  c.vstransform = true;
  c.loopfilter = true;
  c.fastuvmc = true;
  c.overlap = true;
  CHECK(nvf_vp_bsp_vc1(v, c, view(buf)) == NvFermiStatus::Ok);
  CHECK(rd16(buf, 0) == 1280 && rd16(buf, 2) == 720 && buf[4] == 2 && buf[7] == 1 && buf[0xa] == 1 && buf[0xb] == 0 && buf[0xe] == 1);
  CHECK(buf[0xf] == 7 && buf[0x10] == 2 && buf[0x13] == 3 && buf[0x16] == 1 && buf[0x17] == 1 && buf[0x18] == 0);
  CHECK(nvf_vp_frame_sizes(v, v.inter_bytes, 1, &s) == NvFermiStatus::Ok);
  CHECK(nvf_vp_vp_vc1(v, s, c, view(buf)) == NvFermiStatus::Ok);
  CHECK(rd32(buf, b + 0) == 240 && rd32(buf, b + 4) == 0 && rd32(buf, b + 8) == s.ring_size && rd32(buf, b + 0xc) == 1280 &&
        rd32(buf, b + 0x10) == 1280);
  CHECK(rd32(buf, b + 0x18) == v.y2 && rd32(buf, b + 0x20) == v.cbcr && rd32(buf, b + 0x24) == v.cbcr2);
  CHECK(rd16(buf, b + 0x2c) == 1280 && rd16(buf, b + 0x2e) == 720 && buf[b + 0x30] == 2 && buf[b + 0x31] == 1 && buf[b + 0x32] == 1 &&
        buf[b + 0x33] == 2 && buf[b + 0x34] == 1 && buf[b + 0x35] == 3 && buf[b + 0x36] == 0);
  c.profile = 3;
  CHECK(nvf_vp_bsp_vc1(v, c, view(buf)) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_bsp_vc1(m, NvFermiVpVc1Picture{}, view(buf)) == NvFermiStatus::BadArgument);   // the wrong codec's layout

  const NvFermiVpLayout h = h264_1080p();
  NvFermiVpH264Picture q;
  q.log2_max_frame_num_minus4 = 5;
  q.pic_order_cnt_type = 2;
  q.log2_max_pic_order_cnt_lsb_minus4 = 3;
  q.frame_mbs_only = false;
  q.direct_8x8_inference = true;
  q.entropy_coding_mode = true;
  q.num_ref_idx_l0_active_minus1 = 3;
  q.num_ref_idx_l1_active_minus1 = 1;
  q.weighted_bipred_idc = 2;
  q.pic_init_qp_minus26 = -3;
  q.transform_8x8_mode = true;
  q.mb_adaptive_frame_field = true;
  q.constrained_intra_pred = true;
  q.field_pic = true;
  q.bottom_field = true;
  q.second_field = true;
  q.is_reference = true;
  q.chroma_qp_index_offset = -2;
  q.second_chroma_qp_index_offset = 4;
  q.frame_num = 0x1234;
  q.target_slot = 2;
  q.top_poc = -6;
  q.bottom_poc = 9;
  q.refs[0] = NvFermiVpH264Reference{true, 3, true, true, false, false, 1, 1, 4, 5, 7};
  q.refs[1] = NvFermiVpH264Reference{true, 1, true, false, true, true, 2, 0, -2, 0, 3};
  for (uint32_t l = 0; l < 6; ++l)
    for (uint32_t i = 0; i < 16; ++i) q.scaling4[l][i] = static_cast<uint8_t>(l * 16 + i);
  for (uint32_t l = 0; l < 2; ++l)
    for (uint32_t i = 0; i < 64; ++i) q.scaling8[l][i] = static_cast<uint8_t>(200 - l * 64 - i);
  CHECK(nvf_vp_bsp_h264(h, q, view(buf)) == NvFermiStatus::Ok);
  CHECK(rd32(buf, 0) == 1 && rd32(buf, 4) == 5 && rd32(buf, 8) == 2 && rd32(buf, 0xc) == 3 && rd32(buf, 0x14) == 0 &&
        rd32(buf, 0x18) == 1 && rd32(buf, 0x1c) == 120 && rd32(buf, 0x20) == 68 && rd32(buf, 0x24) == 1);
  CHECK(rd32(buf, 0x38) == 3 && rd32(buf, 0x3c) == 1 && rd32(buf, 0x44) == 2 && rd32(buf, 0x48) == 0xfffffffd && rd32(buf, 0x54) == 1);
  CHECK(rd32(buf, 0x58) == 0 && buf[0x5c] == 1 && buf[0x5d] == 1 && buf[0x5e] == 0);   // MBAFF forced off for a field picture
  CHECK(nvf_vp_frame_sizes(h, h.inter_bytes, 3, &s) == NvFermiStatus::Ok);
  CHECK(nvf_vp_vp_h264(h, s, q, view(buf)) == NvFermiStatus::Ok);
  CHECK(rd16(buf, b) == 120 && rd16(buf, b + 2) == 68 && rd32(buf, b + 4) == 1920 && rd32(buf, b + 8) == 1920);
  CHECK(rd32(buf, b + 0x10) == 4080 && rd32(buf, b + 0x18) == 8160 && rd32(buf, b + 0x1c) == 10200);
  CHECK(rd32(buf, b + 0x24) == 1566720 / 256 && rd32(buf, b + 0x28) == 360 && rd32(buf, b + 0x2c) == 16018);
  CHECK(rd32(buf, b + 0x30) == 0x27bd95fa);
  CHECK(rd32(buf, b + 0x34) == 0x48d0402);
  CHECK(rd32(buf, b + 0x38) == 0xfffffffa && rd32(buf, b + 0x3c) == 9);
  CHECK(rd32(buf, b + 0x40) == 0x223181 && rd32(buf, b + 0x44) == 4 && rd32(buf, b + 0x48) == 5 && rd32(buf, b + 0x4c) == 7);
  CHECK(rd32(buf, b + 0x50) == 0x54082 && rd32(buf, b + 0x54) == 0xfffffffe && rd32(buf, b + 0x5c) == 3);
  CHECK(rd32(buf, b + 0x60) == 0 && rd32(buf, b + 0x13c) == 0);
  CHECK(buf[b + 0x140] == 0 && buf[b + 0x19f] == 95 && buf[b + 0x1a0] == 200 && buf[b + 0x21f] == 200 - 64 - 63);
  CHECK(rd32(buf, b + 0x220) == 0 && buf[b + 0x2f3] == 0);
  // A frame picture keeps MBAFF in both places.
  q.field_pic = false;
  q.bottom_field = false;
  CHECK(nvf_vp_bsp_h264(h, q, view(buf)) == NvFermiStatus::Ok && rd32(buf, 0x58) == 1);
  CHECK(nvf_vp_vp_h264(h, s, q, view(buf)) == NvFermiStatus::Ok && (rd32(buf, b + 0x30) & 0x61) == 1);
  // Refusals: values outside their fields, slots, the wrong layout, a buffer without the fixed header.
  NvFermiVpH264Picture bad = q;
  bad.target_slot = 5;
  CHECK(nvf_vp_vp_h264(h, s, bad, view(buf)) == NvFermiStatus::BadArgument);
  bad = q, bad.refs[3] = NvFermiVpH264Reference{true, 6};
  CHECK(nvf_vp_vp_h264(h, s, bad, view(buf)) == NvFermiStatus::BadArgument);
  bad = q, bad.refs[3] = NvFermiVpH264Reference{true, 1, false, false, false, true, 3};
  CHECK(nvf_vp_vp_h264(h, s, bad, view(buf)) == NvFermiStatus::BadArgument);
  bad = q, bad.chroma_qp_index_offset = 13;
  CHECK(nvf_vp_vp_h264(h, s, bad, view(buf)) == NvFermiStatus::BadArgument);
  bad = q, bad.pic_init_qp_minus26 = 26;
  CHECK(nvf_vp_vp_h264(h, s, bad, view(buf)) == NvFermiStatus::BadArgument);
  bad = q, bad.chroma_format_idc = 2;
  CHECK(nvf_vp_bsp_h264(h, bad, view(buf)) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_vp_h264(m, s, q, view(buf)) == NvFermiStatus::BadArgument);
  std::vector<uint8_t> small(0x6ff);
  CHECK(nvf_vp_bsp_h264(h, q, view(small)) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_vp_h264(h, s, q, view(small)) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_bsp_mpeg12(m, p, view(small)) == NvFermiStatus::BadArgument);
  CHECK(nvf_vp_vp_vc1(v, s, c, view(small)) == NvFermiStatus::BadArgument);
}

void bitstream() {
  std::vector<uint8_t> buf(1u << 20, 0x77);
  const uint8_t a[5] = {0x65, 1, 2, 3, 4};
  const uint8_t bb[2] = {0x41, 9};
  const ConstByteView slices[2] = {ConstByteView(a), ConstByteView(bb)};
  uint32_t len = 0;
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(slices, 2), true, view(buf), &len) ==
        NvFermiStatus::Ok);
  CHECK(len == 3 + 5 + 3 + 2 + 16);
  const uint8_t want[13] = {0, 0, 1, 0x65, 1, 2, 3, 4, 0, 0, 1, 0x41, 9};
  CHECK(memcmp(buf.data() + 0x700, want, 13) == 0);
  CHECK(rd32(buf, 0x70d) == 0x0b010000 && rd32(buf, 0x711) == 0 && rd32(buf, 0x715) == 0x0b010000 && rd32(buf, 0x719) == 0);
  CHECK(buf[0x71d] == 0x77);
  CHECK(rd32(buf, 0x100) == len && rd32(buf, 0x104) == 0 && rd32(buf, 0x110) == 1 && rd32(buf, 0x124) == 0 && buf[0x1ff] == 0);
  CHECK(buf[0x0ff] == 0x77 && buf[0x200] == 0x77);   // the picture parameters are not this function's
  CHECK(buf[0x500] == 0 && buf[0x6ff] == 0 && buf[0x4ff] == 0x77);
  // Without start codes (MPEG slices carry theirs), and the other markers.
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::Mpeg2, ArrayView<const ConstByteView>(slices, 1), false, view(buf), &len) ==
        NvFermiStatus::Ok);
  CHECK(len == 5 + 16 && buf[0x700] == 0x65 && rd32(buf, 0x705) == 0xb7010000);
  CHECK(nvf_vp_end_marker(NvFermiVpCodec::Vc1) == 0x0a010000 && nvf_vp_end_marker(NvFermiVpCodec::Mpeg1) == 0xb7010000);
  // A frame that does not fit with its 256 spare bytes.
  std::vector<uint8_t> big((1u << 20) - 0x700 - 16 - 0x100 - 3 + 1, 0x11);
  const ConstByteView one[1] = {ConstByteView(big.data(), big.size())};
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(one, 1), true, view(buf), &len) ==
        NvFermiStatus::NoSpace);
  big.pop_back();
  const ConstByteView fits[1] = {ConstByteView(big.data(), big.size())};
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(fits, 1), true, view(buf), &len) ==
        NvFermiStatus::Ok);
  CHECK(len == big.size() + 3 + 16);
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(), true, view(buf), &len) == NvFermiStatus::BadArgument);
  const ConstByteView empty[1] = {ConstByteView()};
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(empty, 1), true, view(buf), &len) ==
        NvFermiStatus::BadArgument);
  std::vector<uint8_t> tiny(0x6ff);
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(slices, 1), true, view(tiny), &len) ==
        NvFermiStatus::BadArgument);
  std::vector<uint8_t> header_only(0x800);
  CHECK(nvf_vp_place_bitstream(NvFermiVpCodec::H264, ArrayView<const ConstByteView>(slices, 1), true, view(header_only), &len) ==
        NvFermiStatus::NoSpace);
}

void status_area() {
  std::vector<uint8_t> area(0x200, 0);
  wr32(area, 0x000, 0x23);
  wr32(area, 0x004, 0x1234);
  wr32(area, 0x008 + 3 * 4, 2);
  wr32(area, 0x100, 0x23);
  wr32(area, 0x104, 0x1200);
  wr32(area, 0x108 + 3 * 4, 1);
  area[0x148 + 3 * 2] = 67;
  wr32(area, 0x168, 0x5ff);
  area[0x16c] = 2;
  area[0x16e] = 1;
  NvFermiVpStatus s;
  CHECK(nvf_vp_read_status(ConstByteView(area.data(), area.size()), 0x23, &s) == NvFermiStatus::Ok);
  CHECK(s.bsp_sequence == 0x23 && s.bsp_position == 0x1234 && s.bsp_frame_status == 2 && s.bsp_done);
  CHECK(s.vp_sequence == 0x23 && s.vp_position == 0x1200 && s.vp_frame_status == 1 && !s.vp_error && s.vp_row == 67 && s.vp_done);
  CHECK(s.end_positions == 2 && s.interrupt_records == 1);
  // Another frame: not done; an error status.
  CHECK(nvf_vp_read_status(ConstByteView(area.data(), area.size()), 0x24, &s) == NvFermiStatus::Ok);
  CHECK(!s.bsp_done && !s.vp_done && s.bsp_frame_status == 0);
  wr32(area, 0x108 + 3 * 4, 5);
  wr32(area, 0x168, 0x500);
  CHECK(nvf_vp_read_status(ConstByteView(area.data(), area.size()), 0x23, &s) == NvFermiStatus::Ok && s.vp_error && !s.vp_done);
  wr32(area, 0x008 + 3 * 4, 3);
  CHECK(nvf_vp_read_status(ConstByteView(area.data(), area.size()), 0x23, &s) == NvFermiStatus::Ok && !s.bsp_done);
  CHECK(nvf_vp_read_status(ConstByteView(area.data(), 0x1ff), 0x23, &s) == NvFermiStatus::BadArgument);
}

}  // namespace

int main() {
  generations_and_limits();
  layouts();
  sizes();
  ucode();
  setup_and_fence();
  bsp();
  vp();
  ppp();
  picture_parameters();
  bitstream();
  status_area();
  return nvfermitest::report("NvFermiVpTest");
}
