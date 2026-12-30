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

// Host test of the NVDEC video device (Tegra.VideoEngines.md 2.1, 2.4, 3, 5): the generated method and structure tables against offsets typed from the
// document, the field writer (bit fields across bytes, refusals), the method program on HW05 and HW06+, the surface layout; then MPEG-1/2 streams of
// tests/data decoded through host1x (tests/FakeNvTegraHost1x.hpp) by the firmware stand-in of tests/FakeNvTegraNvdec.hpp, which checks every picture
// setup, slice buffer and reference surface against a CPU decoder's view of the same stream and writes that decoder's pictures: the session must
// give back exactly the CPU decoder's frames. Then every failure: codecs not offered, engine power, no channel, too many sessions, memory running
// out at every allocation of opening and of decoding, a hung engine (the channel's timeout recovery), an error status, a corrupted stream, the
// device shut down under a live decoder.
//
// Run: tests/run_host_tests.sh NvTegraVideoTest (or scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVideoTest)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path, "rb");
  if (!f) return data;
  uint8_t buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

// The stream cut before every picture start code (00 00 01 00): each packet a picture, the first with the headers before it.
std::vector<std::vector<uint8_t>> packets_of(const std::vector<uint8_t>& s) {
  std::vector<std::vector<uint8_t>> out;
  size_t start = 0;
  bool seen_picture = false;
  for (size_t i = 0; i + 3 < s.size(); ++i) {
    if (s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1 && s[i + 3] == 0) {
      if (seen_picture) {
        out.emplace_back(s.begin() + long(start), s.begin() + long(i));
        start = i;
      }
      seen_picture = true;
    }
  }
  if (start < s.size()) out.emplace_back(s.begin() + long(start), s.end());
  return out;
}

struct Frame {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> bytes;
  int64_t pts = 0;
  bool operator==(const Frame& o) const { return width == o.width && height == o.height && bytes == o.bytes && pts == o.pts; }
};

Frame frame_of(const VideoFrame& f) {
  Frame out;
  out.width = f.format.width;
  out.height = f.format.height;
  out.pts = f.pts_us;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t rows = f.format.plane_height(p), bytes = f.format.plane_stride(p);
    for (uint32_t y = 0; y < rows; ++y) out.bytes.insert(out.bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + bytes);
  }
  return out;
}

// What a CPU decoder makes of a stream: its frames (I420) and its pictures in decoding order.
struct Reference {
  NvdecReferenceObserver observer;
  std::vector<Frame> frames;
};

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 16 ? 16 : alignment;
    return aligned_alloc(a, (size + a - 1) / a * a);
  }
  void deallocate(void* p) override { free(p); }
};

void reference_decode(const std::vector<std::vector<uint8_t>>& packets, Reference* out) {
  HeapAllocator heap;
  Mpeg2Decoder cpu(heap);
  cpu.set_frame_observer(&out->observer);
  VideoFrame f;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& p : packets) {
    (void)cpu.decode(ConstByteView(p.data(), p.size()), pts);
    pts += 40000;
    while (cpu.receive(&f)) out->frames.push_back(frame_of(f));
  }
  cpu.flush();
  while (cpu.receive(&f)) out->frames.push_back(frame_of(f));
}

// Feeds the packets through a decoder; the frames it gives back.
std::vector<Frame> decode_all(IVideoDecoder& decoder, const std::vector<std::vector<uint8_t>>& packets, uint32_t* invalid = nullptr) {
  std::vector<Frame> frames;
  VideoFrame f;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& p : packets) {
    VideoPacket packet;
    packet.data = ConstByteView(p.data(), p.size());
    packet.pts_us = pts;
    pts += 40000;
    for (int tries = 0; tries < 64; ++tries) {
      const SubmitResult r = decoder.submit(packet);
      if (r == SubmitResult::Full) {
        while (decoder.receive(&f)) frames.push_back(frame_of(f));
        continue;
      }
      if (r == SubmitResult::Invalid && invalid) ++*invalid;
      break;
    }
    while (decoder.receive(&f)) frames.push_back(frame_of(f));
  }
  decoder.flush();
  while (decoder.receive(&f)) frames.push_back(frame_of(f));
  return frames;
}

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    ++gets;
    if (fail) return -5;
    ++users;
    return 0;
  }
  void put() override { --users; }
  int gets = 0, users = 0;
  bool fail = false;
};

void expect_clean_at(FakeNvTegraNvdec& nvdec, FakeNvTegraHost1x& host1x, int line) {
  bool bad = false;
  for (const std::string& v : nvdec.violations) {
    printf("FAILED line %d: NVDEC model: %s\n", line, v.c_str());
    bad = true;
  }
  for (const std::string& v : host1x.violations()) {
    printf("FAILED line %d: host1x model: %s\n", line, v.c_str());
    bad = true;
  }
  if (bad) ++g_failed;
  nvdec.violations.clear();
  host1x.clear_violations();
}
#define expect_clean(rig) expect_clean_at((rig).nvdec, (rig).board.host1x, __LINE__)

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraNvdec nvdec;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraVideoDevice device;
  bool started = false;

  explicit Rig(NvTegraSoc soc) : board(soc), nvdec(board.host1x, board.arena) {
    started = host1x.start(board.config(false)) == NvTegraHost1x::StartError::None && device.start(link_config());
  }
  NvTegraNvdecLink::Config link_config() {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kNvDec;
    c.client.classes[0] = host1x_class::kNvDec;
    c.client.engine = &power;
    c.allocator = &board.arena;
    return c;
  }
  UniquePointer<IVideoDecoder> decoder(PixelFormat output = PixelFormat::I420) {
    DecoderConfig config;
    config.codec = VideoCodec::Mpeg2;
    config.output = output;
    return device.create_decoder(config);
  }
};

// --- tables, fields, program

void test_tables() {
  // Offsets typed from Tegra.VideoEngines.md (the C5B0 table, nvdec_mpeg2_pic_s, nvdec_status_s, nvdec_display_param_s, nvdec_h264_pic_s).
  CHECK(nvdec_method::kSetApplicationId == 0x200 && nvdec_method::kExecute == 0x300 && nvdec_method::kSetControlParams == 0x400);
  CHECK(nvdec_method::kSetDrvPicSetupOffset == 0x404 && nvdec_method::kSetInBufBaseOffset == 0x408 && nvdec_method::kSetPictureIndex == 0x40c);
  CHECK(nvdec_method::kSetSliceOffsetsBufOffset == 0x410 && nvdec_method::kSetNvdecStatusOffset == 0x424);
  CHECK(nvdec_method::kSetPictureLumaOffset0 == 0x430 && nvdec_method::kSetPictureLumaOffset16 == 0x470);
  CHECK(nvdec_method::kSetPictureChromaOffset0 == 0x474 && nvdec_method::kSetPictureChromaOffset16 == 0x4b4);
  CHECK(nvdec_method::kH264SetMbhistBufOffset == 0x500 && nvdec_method::kVp9SetFilterBufferOffset == 0x5dc);
  CHECK(nvdec_field::kSetApplicationIdIdMpeg12 == 1 && nvdec_field::kSetApplicationIdIdHevc == 7 && nvdec_field::kSetControlParamsCodecTypeMpeg1 == 0);
  CHECK(nvdec_field::kExecuteAwakenShift == 8 && nvdec_field::kSetControlParamsErrorFrmIdxShift == 7 && nvdec_field::kSetControlParamsErrorFrmIdxWidth == 6);
  namespace P = nvdec_layout::nvdec_mpeg2_pic_s;
  CHECK(P::kSize == 344 && P::stream_len.offset == 0x48 && P::slice_count.offset == 0x4c && P::FrameWidth.offset == 0x54 && P::FrameWidth.bytes == 2);
  CHECK(P::f_code.offset == 0x60 && P::f_code.bytes == 4 && P::quant_mat_8x8intra.offset == 0xa8 && P::quant_mat_8x8nonintra.offset == 0xe8);
  CHECK(P::tileFormat.offset == 0x5e && P::tileFormat.shift == 0 && P::tileFormat.width == 2 && P::gob_height.shift == 2 && P::gob_height.width == 3);
  CHECK(P::displayPara.offset == 0x130 && P::displayPara.bytes == 28 && P::ssm.offset == 0x14c && P::encryption_params.bytes == 52);
  namespace S = nvdec_layout::nvdec_status_s;
  CHECK(S::kSize == 56 && S::error_status.offset == 0x0c && S::slice_header_error_code.offset == 0x34 && S::anonymous_union.bytes == 0x24);
  namespace D = nvdec_layout::nvdec_display_param_s;
  CHECK(D::kSize == 28 && D::OutStride.offset == 1 && D::OutStride.shift == 1 && D::OutStride.width == 8);   // bits 16:9 of the first word
  CHECK(nvdec_layout::nvdec_h264_pic_s::kSize == 764 && nvdec_layout::nvdec_vp8_pic_s::kSize == 192);
  CHECK(kNvdecErrorCount > 100 && kNvdecErrors[0].value == 0);
  CHECK(nvdec_error_name(0x6101) && !strcmp(nvdec_error_name(0x6101), "MPEG12_VLD_ERR_BITSTREAM_ERROR"));
  CHECK(nvdec_error_name(0xdec10906) && !strcmp(nvdec_error_name(0xdec10906), "DEC_ERROR_MPEG12_INVALID_SLICE_COUNT"));
  CHECK(nvdec_error_name(0x12345678) == nullptr);
}

void test_fields() {
  uint8_t storage[16] = {};
  ByteView s(storage, sizeof(storage));
  // A 2-byte and a 4-byte field, little-endian.
  CHECK(video_put(s, NvTegraVideoField{2, 2, 0, 0}, 0xBEEF) && storage[2] == 0xEF && storage[3] == 0xBE);
  CHECK(video_put(s, NvTegraVideoField{4, 4, 0, 0}, 0x11223344) && storage[4] == 0x44 && storage[7] == 0x11);
  CHECK(!video_put(s, NvTegraVideoField{2, 2, 0, 0}, 0x10000));      // does not fit
  CHECK(!video_put(s, NvTegraVideoField{0, 1, 0, 0}, 0x100));
  CHECK(!video_put(s, NvTegraVideoField{14, 4, 0, 0}, 1));            // outside
  CHECK(!video_put(s, NvTegraVideoField{0, 3, 0, 0}, 1));             // not a scalar
  // A bit field across a byte boundary keeps its neighbours.
  storage[8] = 0xFF;
  storage[9] = 0xFF;
  CHECK(video_put(s, NvTegraVideoField{8, 0, 6, 5}, 0x0A));          // bits 6..10 of byte 8 on
  CHECK(storage[8] == 0xBF && storage[9] == 0xFA);
  CHECK(video_get(ConstByteView(storage, 16), NvTegraVideoField{8, 0, 6, 5}).value_or(99) == 0x0A);
  CHECK(!video_put(s, NvTegraVideoField{8, 0, 6, 5}, 0x20));         // 6 bits into 5
  CHECK(!video_put(s, NvTegraVideoField{15, 0, 4, 8}, 1));           // spans past the end
  CHECK(video_put(s, NvTegraVideoField{12, 0, 0, 32}, 0xFFFFFFFFu) && storage[12] == 0xFF && storage[15] == 0xFF);
  CHECK(video_get(ConstByteView(storage, 16), NvTegraVideoField{2, 2, 0, 0}).value_or(0) == 0xBEEF);
  CHECK(!video_get(ConstByteView(storage, 16), NvTegraVideoField{0, 8, 0, 0}).has_value());
  const uint8_t bytes[4] = {1, 2, 3, 4};
  CHECK(video_put_bytes(s, NvTegraVideoField{0, 4, 0, 0}, ConstByteView(bytes, 4)) && storage[0] == 1 && storage[3] == 4);
  CHECK(!video_put_bytes(s, NvTegraVideoField{0, 3, 0, 0}, ConstByteView(bytes, 4)));
  CHECK(!video_put_bytes(s, NvTegraVideoField{14, 4, 0, 0}, ConstByteView(bytes, 4)));
  // Status
  uint8_t status[56] = {};
  status[0] = 10;
  status[4] = 2;
  status[0x0c] = 0x01;
  status[0x0d] = 0x61;
  status[0x34] = 7;
  const Optional<NvTegraNvdecStatus> st = nvdec_read_status(ConstByteView(status, 56));
  CHECK(st && st->mbs_correctly_decoded == 10 && st->mbs_in_error == 2 && st->error_status == 0x6101 && st->slice_header_error_code == 7 && !st->clean());
  CHECK(!nvdec_read_status(ConstByteView(status, 52)).has_value());   // truncated
  uint8_t zero[56] = {};
  CHECK(nvdec_read_status(ConstByteView(zero, 56))->clean());
}

void test_program_and_layout() {
  CHECK(nvdec_control_params(nvdec_field::kSetControlParamsCodecTypeMpeg2) == 0x51);   // MPEG2 | GPTIMER_ON | ERR_CONCEAL_ON
  CHECK(nvdec_control_params(nvdec_field::kSetControlParamsCodecTypeMpeg1) == 0x50);
  CHECK(nvdec_address(0x12345600).value_or(0) == 0x123456 && !nvdec_address(0x12345680).has_value() && !nvdec_address(1ull << 40).has_value());
  CHECK(nvdec_address((1ull << 40) - 256).value_or(0) == 0xFFFFFFFFu);
  const Optional<NvTegraNvdecSurface> a = nvdec_surface(45, 36);   // 720 x 576
  CHECK(a && a->pitch == 768 && a->rows == 576 && a->chroma_offset == 768ull * 576 && a->bytes == 768ull * 576 * 3 / 2);
  CHECK(nvdec_surface(16, 1)->pitch == 256 && nvdec_surface(17, 1)->pitch == 512);
  CHECK(!nvdec_surface(0, 1) && !nvdec_surface(1, 0) && !nvdec_surface(257, 1) && !nvdec_surface(1, 257) && nvdec_surface(256, 256).has_value());
  // The program: three words a method, then INCR_SYNCPT OP_DONE with the condition at bit 8 (HW05) or 10 (HW06+).
  const NvTegraNvdecMethod methods[] = {{0x200, 1}, {0x300, 0x100}};
  uint32_t words[16] = {};
  const NvTegraHost1xLayout hw05 = host1x_layout(*soc_info(NvTegraSoc::Tegra210)), hw06 = host1x_layout(*soc_info(NvTegraSoc::Tegra186));
  CHECK(nvdec_program(ArrayView<const NvTegraNvdecMethod>(methods, 2), 5, hw05, ArrayView<uint32_t>(words, 16)) == 8);
  CHECK(words[0] == op::incr(0x10, 2) && words[1] == 0x80 && words[2] == 1 && words[3] == op::incr(0x10, 2) && words[4] == 0xC0 && words[5] == 0x100);
  CHECK(words[6] == op::nonincr(0, 1) && words[7] == ((1u << 8) | 5));
  CHECK(nvdec_program(ArrayView<const NvTegraNvdecMethod>(methods, 2), 300, hw06, ArrayView<uint32_t>(words, 16)) == 8 && words[7] == ((1u << 10) | 300));
  CHECK(nvdec_program(ArrayView<const NvTegraNvdecMethod>(methods, 2), 5, hw05, ArrayView<uint32_t>(words, 7)) == 0);   // no room
}

// The picture setup by itself, against the offsets of the document.
void test_mpeg2_setup() {
  mpeg2::SequenceHeader seq;
  seq.horizontal_size = 720;
  seq.vertical_size = 480;
  seq.mb_width = 45;
  seq.mb_height = 30;
  mpeg2::PictureHeader pic;
  pic.type = mpeg2::kPictureB;
  pic.structure = mpeg2::kBottomField;
  pic.f_code[0][0] = 1;
  pic.f_code[0][1] = 2;
  pic.f_code[1][0] = 3;
  pic.f_code[1][1] = 4;
  pic.intra_dc_precision = 2;
  pic.alternate_scan = pic.q_scale_type = pic.top_field_first = pic.intra_vlc_format = pic.concealment_motion_vectors = true;
  mpeg2::OffloadPicture o;
  o.seq = &seq;
  o.pic = &pic;
  o.second_field = true;
  for (int i = 0; i < 64; ++i) {
    o.intra_matrix[i] = uint8_t(i + 1);
    o.non_intra_matrix[i] = uint8_t(100 + i);
  }
  uint8_t out[400];
  memset(out, 0xEE, sizeof(out));
  const NvTegraNvdecSurface surface = *nvdec_surface(45, 30);
  CHECK(nvdec_mpeg2_picture_setup(o, surface, 1234, 3, ByteView(out, sizeof(out))));
  auto le = [&](uint32_t at, uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v |= uint32_t(out[at + i]) << (8 * i);
    return v;
  };
  CHECK(le(0x48, 4) == 1234 && le(0x4c, 4) == 3 && le(0x54, 2) == 720 && le(0x56, 2) == 480 && out[0x58] == 2 && out[0x59] == 3 && out[0x5a] == 2);
  CHECK(out[0x5b] == 0 && out[0x5c] == 1 && out[0x5d] == 1 && out[0x5e] == 0 && out[0x60] == 1 && out[0x61] == 2 && out[0x62] == 3 && out[0x63] == 4);
  CHECK(le(0x64, 2) == 45 && le(0x66, 2) == 30 && le(0x68, 4) == 768 && le(0x6c, 4) == 768 && le(0x8e, 2) == 1 && le(0x90, 2) == 1);
  CHECK(le(0x98, 4) == 1 && le(0x9c, 4) == 1 && le(0xa0, 4) == 0 && out[0xa8] == 1 && out[0xe7] == 64 && out[0xe8] == 100 && out[0x127] == 163);
  CHECK(out[0x00] == 0 && out[0x14b] == 0 && out[0x157] == 0 && out[344] == 0xEE);   // zeroed to its end, nothing past it
  CHECK(!nvdec_mpeg2_picture_setup(o, surface, 1, 1, ByteView(out, 343)));        // too small
  mpeg2::OffloadPicture none;
  CHECK(!nvdec_mpeg2_picture_setup(none, surface, 1, 1, ByteView(out, sizeof(out))));
  seq.horizontal_size = 70000;                                                     // does not fit FrameWidth (16 bits)
  CHECK(!nvdec_mpeg2_picture_setup(o, surface, 1, 1, ByteView(out, sizeof(out))));
}

// --- streams

void check_stream(NvTegraSoc soc, const char* path, PixelFormat output = PixelFormat::I420) {
  const std::vector<uint8_t> stream = read_file(path);
  if (stream.empty()) {
    printf("FAILED: %s missing\n", path);
    ++g_failed;
    return;
  }
  const std::vector<std::vector<uint8_t>> packets = packets_of(stream);
  Reference ref;
  reference_decode(packets, &ref);
  Rig rig(soc);
  CHECK(rig.started);
  rig.nvdec.reference = &ref.observer.pictures;
  {
    UniquePointer<IVideoDecoder> decoder = rig.decoder();
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    CHECK(rig.power.users == 1 && rig.device.sessions() == 1);
    const std::vector<Frame> frames = decode_all(*decoder, packets);
    const NvTegraMpeg2Decoder& d = static_cast<const NvTegraMpeg2Decoder&>(*decoder);
    const bool same = frames.size() == ref.frames.size() && frames == ref.frames;
    if (!same) printf("  %s on %s: %zu frames, the CPU decoder %zu\n", path, soc_info(soc)->name, frames.size(), ref.frames.size());
    CHECK(same);
    CHECK(d.engine_statistics().pictures == ref.observer.pictures.size() && d.engine_statistics().failed == 0 && d.engine_statistics().damaged == 0);
    CHECK(d.engine_statistics().missing_references == 0 && d.engine_statistics().cpu_sequences == 0);
    CHECK(rig.nvdec.executes == ref.observer.pictures.size() && decoder->statistics().errors == 0 && decoder->statistics().frames == frames.size());
    CHECK(decoder->output_format().width == ref.frames.front().width && decoder->output_format().pixel_format == PixelFormat::I420);
    // SET_PICTURE_INDEX counts the pictures of the session.
    bool counted = true;
    for (uint32_t i = 0; i < rig.nvdec.picture_indices.size(); ++i) counted &= rig.nvdec.picture_indices[i] == i;
    CHECK(counted);
    expect_clean(rig);
  }
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);   // the session gave the engine and its channel back
  (void)output;
}

void test_streams() {
  const char* const streams[] = {"tests/data/mpeg2_ibp.m2v", "tests/data/mpeg2_intra.m2v", "tests/data/mpeg2_ipp.m2v", "tests/data/mpeg2_matrix.m2v",
                                 "tests/data/mpeg2_interlaced.m2v", "tests/data/mpeg2_interlaced_bff.m2v", "tests/data/mpeg2_syn_fields.m2v",
                                 "tests/data/mpeg2_syn_fields_bff.m2v", "tests/data/mpeg2_syn_frames.m2v", "tests/data/mpeg2_oddsize.m2v",
                                 "tests/data/mpeg2_alt.m2v", "tests/data/mpeg2_dc10.m2v", "tests/data/mpeg2_lowrate.m2v", "tests/data/mpeg1_ibp.m1v",
                                 "tests/data/mpeg1_matrix.m1v"};
  for (const char* s : streams) check_stream(NvTegraSoc::Tegra210, s);
  // HW06 (wide gathers, the condition at bit 10) and HW07/HW08.
  check_stream(NvTegraSoc::Tegra186, "tests/data/mpeg2_ibp.m2v");
  check_stream(NvTegraSoc::Tegra194, "tests/data/mpeg2_syn_fields.m2v");
  check_stream(NvTegraSoc::Tegra234, "tests/data/mpeg2_interlaced.m2v");
}

// A BGRA session: the same pictures, converted.
void test_bgra_output() {
  const std::vector<std::vector<uint8_t>> packets = packets_of(read_file("tests/data/mpeg2_ibp.m2v"));
  Reference ref;
  reference_decode(packets, &ref);
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.observer.pictures;
  UniquePointer<IVideoDecoder> decoder = rig.decoder(PixelFormat::Bgra8888);
  CHECK(decoder.get() != nullptr);
  if (!decoder) return;
  const std::vector<Frame> frames = decode_all(*decoder, packets);
  CHECK(frames.size() == ref.frames.size() && !frames.empty() && frames[0].bytes.size() == uint64_t{frames[0].width} * frames[0].height * 4);
  CHECK(decoder->output_format().pixel_format == PixelFormat::Bgra8888);
  expect_clean(rig);
}

// --- the device and its failures

void test_device() {
  Rig rig(NvTegraSoc::Tegra210);
  CHECK(rig.started && rig.device.running() && rig.device.initialize());
  const VideoCodecInfo& info = rig.device.info();
  const uint32_t offered = codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1) | codec_mask(VideoCodec::Vp9) | codec_mask(VideoCodec::Hevc);
  CHECK(info.hardware_engine && info.accelerated && info.decode_codecs == offered && info.encode_codecs == 0);
  CHECK(info.accelerated_decode_codecs == offered && info.max_width == 4096 && info.max_height == 4096);
  CHECK(rig.device.can_decode(VideoCodec::Mpeg2) && rig.device.can_decode(VideoCodec::Vp9) && rig.device.can_decode(VideoCodec::Vc1) &&
        rig.device.can_decode(VideoCodec::Hevc) && !rig.device.can_decode(VideoCodec::H264));
  CHECK(!strcmp(rig.device.engine_summary(), "NVDEC on tegra210: MPEG-1/2, VC-1, VP9, HEVC decode"));
  // Codecs not offered, and encoders.
  for (VideoCodec c : {VideoCodec::H264, VideoCodec::Vp8, VideoCodec::Mpeg4, VideoCodec::Av1}) {
    DecoderConfig config;
    config.codec = c;
    CHECK(rig.device.create_decoder(config).get() == nullptr && !strcmp(rig.device.last_error(), "codec not offered"));
  }
  EncoderConfig ec;
  ec.codec = VideoCodec::H264;
  CHECK(rig.device.create_encoder(ec).get() == nullptr && !strcmp(rig.device.last_error(), "encoding not offered"));
  CHECK(rig.device.info().encode_codecs == 0);
  CHECK(rig.power.gets == 0);
  // An MPEG-2 configuration with a configuration record is not MPEG-2's.
  DecoderConfig odd;
  odd.codec = VideoCodec::Mpeg2;
  const uint8_t record[2] = {1, 2};
  odd.codec_config = ConstByteView(record, 2);
  CHECK(rig.device.create_decoder(odd).get() == nullptr);
  // The engine does not power up.
  rig.power.fail = true;
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0);
  rig.power.fail = false;
  // No channel left.
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* c = rig.host1x.acquire_channel()) taken.push_back(c);
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "no channel") && rig.power.users == 0);
  for (NvTegraChannel* c : taken) rig.host1x.release_channel(c);
  // At most kMaxSessions.
  std::vector<UniquePointer<IVideoDecoder>> sessions;
  for (uint32_t i = 0; i < NvTegraNvdecLink::kMaxSessions; ++i) sessions.push_back(rig.decoder());
  bool all = true;
  for (const UniquePointer<IVideoDecoder>& s : sessions) all &= s.get() != nullptr;
  CHECK(all && rig.device.sessions() == NvTegraNvdecLink::kMaxSessions && rig.power.users == int(NvTegraNvdecLink::kMaxSessions));
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "too many sessions"));
  sessions.clear();
  CHECK(rig.device.sessions() == 0 && rig.power.users == 0);
  // A device without what it needs does not start.
  NvTegraVideoDevice bad;
  NvTegraNvdecLink::Config c = rig.link_config();
  c.client.host1x_class = host1x_class::kVic;
  CHECK(!bad.start(c) && !bad.running() && bad.create_decoder(DecoderConfig{}).get() == nullptr && !strcmp(bad.last_error(), "not running"));
  c = rig.link_config();
  c.host1x = nullptr;
  CHECK(!bad.start(c));
  c = rig.link_config();
  c.client.shared_domain = true;   // attached to a shared domain it was not given
  CHECK(!bad.start(c));
  expect_clean(rig);
}

// Memory runs out at every allocation of opening a session, then of decoding.
void test_out_of_memory() {
  const std::vector<std::vector<uint8_t>> packets = packets_of(read_file("tests/data/mpeg2_ibp.m2v"));
  Reference ref;
  reference_decode(packets, &ref);
  Rig rig(NvTegraSoc::Tegra210);
  const uint64_t device_before = rig.board.arena.live_device_allocations();
  bool opened = false;
  for (uint32_t n = 0; n < 40 && !opened; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<IVideoDecoder> d = rig.decoder();
    rig.board.arena.clear_failures();
    opened = d.get() != nullptr;
    if (!opened) CHECK(rig.power.users == 0 && rig.device.sessions() == 0 && rig.board.arena.live_device_allocations() == device_before);
  }
  CHECK(opened);
  CHECK(rig.board.arena.live_device_allocations() == device_before && rig.power.users == 0);
  // Decoding: device memory fails after n more allocations; the pictures that could not get memory are failed (grey), nothing breaks, and once memory
  // is back the stream decodes.
  for (uint32_t n = 0; n < 6; ++n) {
    rig.nvdec.skip_checks = true;   // (the pictures that failed shift the reference)
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) continue;
    rig.board.arena.fail_after(n, /*device_only=*/true);
    const std::vector<Frame> frames = decode_all(*d, packets);
    rig.board.arena.clear_failures();
    const NvTegraMpeg2Decoder& m = static_cast<const NvTegraMpeg2Decoder&>(*d);
    CHECK(m.engine_statistics().failed > 0 && d->statistics().errors >= m.engine_statistics().failed);
    CHECK(frames.size() == ref.frames.size());   // the pictures still come out (the failed ones grey)
    d.reset();
    CHECK(rig.board.arena.live_device_allocations() == device_before);
  }
  rig.nvdec.violations.clear();
}

// A hung engine: the job times out, the channel recovers it, the picture fails, and the session goes on.
void test_hang_and_errors() {
  const std::vector<std::vector<uint8_t>> packets = packets_of(read_file("tests/data/mpeg2_intra.m2v"));
  Reference ref;
  reference_decode(packets, &ref);
  {
    Rig rig(NvTegraSoc::Tegra210);
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) return;
    rig.board.host1x.hang(FakeNvTegraNvdec::kClass);
    std::vector<std::vector<uint8_t>> first(packets.begin(), packets.begin() + 2);
    (void)decode_all(*d, first);
    const NvTegraMpeg2Decoder& m = static_cast<const NvTegraMpeg2Decoder&>(*d);
    CHECK(m.engine_statistics().failed == 2 && m.engine_statistics().pictures == 0);
    rig.board.host1x.hang(FakeNvTegraNvdec::kClass, false);
    d->reset();
    (void)decode_all(*d, packets);
    CHECK(m.engine_statistics().pictures == ref.observer.pictures.size() && m.engine_statistics().failed == 2);
    rig.nvdec.violations.clear();
    rig.board.host1x.clear_violations();
  }
  {
    // An error status: the picture is counted damaged (concealed by the engine) and still given out.
    Rig rig(NvTegraSoc::Tegra186);
    rig.nvdec.reference = &ref.observer.pictures;
    rig.nvdec.error_status = 0x6101;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) return;
    const std::vector<Frame> frames = decode_all(*d, packets);
    const NvTegraMpeg2Decoder& m = static_cast<const NvTegraMpeg2Decoder&>(*d);
    CHECK(frames == ref.frames && m.engine_statistics().damaged == ref.observer.pictures.size());
    CHECK(m.last_status().error_status == 0x6101 && m.last_status().mbs_in_error == 1 && d->statistics().errors == ref.observer.pictures.size());
    expect_clean(rig);
  }
}

// Corrupted streams: bits flipped all over and the stream cut short. Nothing may reach outside its buffers; the decoder goes on.
void test_corrupted() {
  std::vector<uint8_t> stream = read_file("tests/data/mpeg2_ibp.m2v");
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.skip_checks = true;
  for (int seed = 1; seed <= 4; ++seed) {
    std::vector<uint8_t> bad = stream;
    uint32_t x = 0x9E3779B9u * uint32_t(seed);
    for (size_t i = 64; i < bad.size(); i += 97) {
      x = x * 1664525u + 1013904223u;
      bad[i] ^= uint8_t(1u << (x >> 29));
    }
    if (seed == 4) bad.resize(bad.size() / 3);
    Reference ref;
    reference_decode(packets_of(bad), &ref);
    rig.nvdec.reference = &ref.observer.pictures;
    UniquePointer<IVideoDecoder> d = rig.decoder();
    CHECK(d.get() != nullptr);
    if (!d) continue;
    (void)decode_all(*d, packets_of(bad));
    for (const std::string& v : rig.nvdec.violations) {
      if (v.find("outside device memory") != std::string::npos) {
        printf("FAILED: corrupted stream %d: %s\n", seed, v.c_str());
        ++g_failed;
      }
    }
    rig.nvdec.violations.clear();
  }
  CHECK(rig.board.host1x.violations().empty());
}

// The device goes while a decoder lives: the decoder refuses everything, its hardware was given back, and it can be destroyed afterwards.
void test_shutdown_under_decoder() {
  const std::vector<std::vector<uint8_t>> packets = packets_of(read_file("tests/data/mpeg2_ibp.m2v"));
  Reference ref;
  reference_decode(packets, &ref);
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.observer.pictures;
  const uint64_t before = rig.board.arena.live_device_allocations();
  UniquePointer<IVideoDecoder> d = rig.decoder();
  CHECK(d.get() != nullptr);
  if (!d) return;
  std::vector<std::vector<uint8_t>> first(packets.begin(), packets.begin() + 3);
  (void)decode_all(*d, first);
  CHECK(rig.power.users == 1);
  rig.device.shutdown();
  CHECK(!rig.device.running() && rig.power.users == 0 && rig.board.arena.live_device_allocations() == before);
  VideoPacket p;
  p.data = ConstByteView(packets[3].data(), packets[3].size());
  CHECK(d->submit(p) == SubmitResult::Invalid);
  VideoFrame f;
  CHECK(!d->receive(&f));
  // Every channel is free again.
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* c = rig.host1x.acquire_channel()) taken.push_back(c);
  CHECK(taken.size() == rig.host1x.channel_count());
  for (NvTegraChannel* c : taken) rig.host1x.release_channel(c);
  CHECK(rig.decoder().get() == nullptr && !strcmp(rig.device.last_error(), "not running"));
  d.reset();
  CHECK(rig.power.users == 0);
  // Started again, it serves new sessions.
  CHECK(rig.device.start(rig.link_config()));
  rig.nvdec.reference = nullptr;
  rig.nvdec.skip_checks = true;
  UniquePointer<IVideoDecoder> again = rig.decoder();
  CHECK(again.get() != nullptr && rig.power.users == 1);
  rig.nvdec.violations.clear();
}

}  // namespace

int main() {
  test_tables();
  test_fields();
  test_program_and_layout();
  test_mpeg2_setup();
  test_streams();
  test_bgra_output();
  test_device();
  test_out_of_memory();
  test_hang_and_errors();
  test_corrupted();
  test_shutdown_under_decoder();
  if (g_failed) {
    printf("NvTegraVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraVideoTest: all passed\n");
  return 0;
}
