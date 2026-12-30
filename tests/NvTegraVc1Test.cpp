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

// Host test of VC-1 decoding on NVDEC (Tegra.VideoEngines.md 2.4, the C5B0 methods, nvdec_vc1_pic_s and the vc1_* enumerations of 5): the generated
// structure against offsets typed from the document; the value mappings (MVMODE, TTFRM, PQDIFF/ABSPQ, PTYPE) and the buffer sizes; the setup writer's
// refusals; then the VC-1 streams of tests/data (Simple, Main and Advanced profile: I, P, B, BI and skipped pictures, intensity compensation, the
// quantizer and transform variations, odd sizes) decoded through host1x by the firmware stand-in of tests/FakeNvTegraVc1.hpp, which checks every
// picture setup, the picture data, the buffers and the reference surfaces' content against the CPU decoder's own view of the same picture and writes
// that decoder's pictures: the session must give back exactly the CPU decoder's frames. Interlaced, range-reduced and range-mapped streams are decoded on
// the CPU. Then every failure: a refused configuration, engine power, no channel, memory running out while opening and decoding, a hung engine, an
// error status, corrupted streams, the device shut down under a live decoder.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVc1Test
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraVc1.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVc1.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"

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

uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24; }

// A test stream: its configuration (Simple and Main profile: STRUCT_C and the size of an RCV file) and one packet per frame.
struct Stream {
  bool advanced = false;
  uint8_t struct_c[4] = {};
  uint32_t width = 0, height = 0;
  std::vector<std::vector<uint8_t>> packets;
};

bool load_rcv(const std::vector<uint8_t>& d, Stream* s) {
  if (d.size() < 36 || (le32(d, 0) >> 24) != 0xC5 || le32(d, 4) != 4) return false;
  memcpy(s->struct_c, &d[8], 4);
  s->height = le32(d, 12);
  s->width = le32(d, 16);
  size_t pos = 36;
  while (pos + 8 <= d.size()) {
    const size_t n = d[pos] | d[pos + 1] << 8 | d[pos + 2] << 16;
    if (n > d.size() - pos - 8) return false;
    s->packets.emplace_back(d.begin() + long(pos + 8), d.begin() + long(pos + 8 + n));
    pos += 8 + n;
  }
  return !s->packets.empty();
}

// An Advanced profile elementary stream, cut into frames: every sequence header, entry point and frame unit starts a packet unless a frame unit is
// still open before it (the headers belong to the frame behind them); slices stay with their frame.
bool load_advanced(const std::vector<uint8_t>& d, Stream* s) {
  s->advanced = true;
  size_t begin = 0;
  bool in_frame = false, started = false;
  for (size_t i = 0; i + 4 <= d.size(); ++i) {
    if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
    const int code = d[i + 3];
    if (code != 0x0F && code != 0x0E && code != 0x0D && code != 0x0B && code != 0x0C) continue;
    if (code != 0x0B && code != 0x0C && (in_frame || !started)) {
      if (started) s->packets.emplace_back(d.begin() + long(begin), d.begin() + long(i));
      begin = i;
    }
    started = true;
    in_frame = code == 0x0D || code == 0x0B || code == 0x0C;
  }
  if (started) s->packets.emplace_back(d.begin() + long(begin), d.end());
  return !s->packets.empty();
}

bool load(const char* name, Stream* s) {
  char path[160];
  snprintf(path, sizeof path, "tests/data/vc1_%s.rcv", name);
  std::vector<uint8_t> d = read_file(path);
  if (!d.empty()) return load_rcv(d, s);
  snprintf(path, sizeof path, "tests/data/vc1_%s.vc1", name);
  d = read_file(path);
  return !d.empty() && load_advanced(d, s);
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

using SequenceHeaderOf = hardware::vc1::SequenceHeader;

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 16 ? 16 : alignment;
    return aligned_alloc(a, (size + a - 1) / a * a);
  }
  void deallocate(void* p) override { free(p); }
};

// A stream: its packets, the CPU decoder's frames, and the CPU decoder's pictures as the engine must be told of them.
struct Reference {
  Stream stream;
  std::vector<Frame> frames;
  std::unique_ptr<Vc1ReferenceObserver> observer;
  bool offloadable = false;   // progressive, not range reduced or mapped: the engine is given every picture
  const std::vector<Vc1RefPicture>& engine() const { return observer->pictures; }
};

bool make_reference(const char* name, Reference* ref) {
  if (!load(name, &ref->stream)) {
    printf("FAILED: stream vc1_%s missing\n", name);
    ++g_failed;
    return false;
  }
  HeapAllocator heap;
  Vc1Decoder cpu(heap);
  ref->observer.reset(new Vc1ReferenceObserver());
  if (!ref->stream.advanced && !cpu.configure(ConstByteView(ref->stream.struct_c, 4), ref->stream.width, ref->stream.height)) return false;
  cpu.set_frame_observer(ref->observer.get());
  VideoFrame f;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& p : ref->stream.packets) {
    (void)cpu.decode(ConstByteView(p.data(), p.size()), pts);
    pts += 40000;
    while (cpu.receive(&f)) ref->frames.push_back(frame_of(f));
  }
  cpu.flush();
  while (cpu.receive(&f)) ref->frames.push_back(frame_of(f));
  // The CPU decoder decides at its sequence setup (the sequence header, or an entry point that changes the size), before the entry points of these
  // streams turn range mapping on: such a stream stays with the engine, which is right, as range mapping changes only the output, which the CPU
  // decoder makes from the reconstruction (the references are not mapped).
  ref->offloadable = !ref->engine().empty();
  if (ref->offloadable) {
    const SequenceHeaderOf& q = ref->engine()[0].seq;
    ref->offloadable = !q.interlace && !q.rangered;
  }
  for (const Vc1RefPicture& p : ref->engine()) ref->offloadable &= p.pic.fcm == 0;
  return !ref->frames.empty();
}

std::vector<Frame> decode_all(IVideoDecoder& decoder, const std::vector<std::vector<uint8_t>>& packets) {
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

void expect_clean_at(FakeNvTegraVc1& nvdec, FakeNvTegraHost1x& host1x, int line) {
  bool bad = false;
  size_t shown = 0;
  for (const std::string& v : nvdec.violations) {
    if (shown++ < 12) printf("FAILED line %d: NVDEC model: %s\n", line, v.c_str());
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
  FakeNvTegraVc1 nvdec;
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
  UniquePointer<IVideoDecoder> decoder(const Stream& stream, PixelFormat output = PixelFormat::I420) {
    DecoderConfig config;
    config.codec = VideoCodec::Vc1;
    config.output = output;
    if (!stream.advanced) {
      config.codec_config = ConstByteView(stream.struct_c, 4);
      config.width = stream.width;
      config.height = stream.height;
    }
    return device.create_decoder(config);
  }
};

const NvTegraVc1Decoder& vc1_of(const UniquePointer<IVideoDecoder>& d) { return static_cast<const NvTegraVc1Decoder&>(*d); }

// --- tables and mappings

void test_tables() {
  namespace M = nvdec_method;
  namespace L = nvdec_layout::nvdec_vc1_pic_s;
  CHECK(M::kSetHistoryOffset == 0x418 && M::kSetPicScratchBufOffset == 0x4b8 && M::kSetSliceOffsetsBufOffset == 0x410 && M::kSetInBufBaseOffset == 0x408);
  CHECK(nvdec_field::kSetApplicationIdIdVc1 == 2 && nvdec_field::kSetControlParamsCodecTypeVc1 == 2);
  CHECK(nvdec_control_params(2) == (2u | 1u << 4 | 1u << 6));
  // nvdec_vc1_pic_s (section 5).
  CHECK(L::kSize == 404 && L::eos.offset == 0x34 && L::eos.bytes == 16 && L::prefixStartCode.offset == 0x44 && L::explicitEOSPresentFlag.offset == 0x4c);
  CHECK(L::stream_len.offset == 0x50 && L::slice_count.offset == 0x54 && L::scratch_pic_buffer_size.offset == 0x58 && L::FrameWidth.offset == 0x60);
  CHECK(L::profile.offset == 0x64 && L::psf.offset == 0x6a && L::tileFormat.offset == 0x6b && L::tileFormat.width == 2 && L::gob_height.shift == 2);
  CHECK(L::multires.offset == 0x6c && L::vstransform.offset == 0x77 && L::refdist.offset == 0x78 && L::fcm.offset == 0x7c && L::ptype.offset == 0x80);
  CHECK(L::pqindex.offset == 0x94 && L::transacfrm.offset == 0xa8 && L::pqdiff.offset == 0xb4 && L::dqbilevel.offset == 0xcc && L::mvmode.offset == 0xd4);
  CHECK(L::lumscale.offset == 0xdc && L::mvtab.offset == 0xe4 && L::bfraction.offset == 0xf4 && L::fptype.offset == 0xf8 && L::intcomp.offset == 0x130);
  CHECK(L::rangeredfrm.offset == 0x138 && L::HistBufferSize.offset == 0x13c && L::FrameStride.offset == 0x140 && L::FrameStride.bytes == 8);
  CHECK(L::luma_top_offset.offset == 0x148 && L::chroma_frame_offset.offset == 0x15c && L::CodedWidth.offset == 0x160 && L::loopfilter.offset == 0x164);
  CHECK(L::ref_memory_layout.offset == 0x167 && L::displayPara.offset == 0x16c && L::ssm.offset == 0x188 && L::ssm.bytes == 12);
}

void test_mappings() {
  using namespace hardware::vc1;
  // vc1_mvmode_e (MIXEDMV 0, 1MV 1, 1MV_HALFPEL 2, 1MV_HALFPEL_BILINEAR 3, INTENSITY_COMPENSATION 4).
  CHECK(nvdec_vc1_mvmode(kMvMixed) == 0 && nvdec_vc1_mvmode(kMv1Mv) == 1 && nvdec_vc1_mvmode(kMv1MvHpel) == 2);
  CHECK(nvdec_vc1_mvmode(kMv1MvHpelBilin) == 3 && nvdec_vc1_mvmode(kMvIntensityComp) == 4 && nvdec_vc1_mvmode(9) == 1 && nvdec_vc1_mvmode(-1) == 1);
  CHECK(nvdec_vc1_ttfrm_code(kTt8x8) == 0 && nvdec_vc1_ttfrm_code(kTt8x4) == 1 && nvdec_vc1_ttfrm_code(kTt4x8) == 2 && nvdec_vc1_ttfrm_code(kTt4x4) == 3);
  CHECK(nvdec_vc1_ttfrm_code(kTt8x4Top) == 0 && nvdec_vc1_ttfrm_code(42) == 0 && nvdec_vc1_ttfrm_code(-3) == 0);
  PictureHeader pic;
  for (int t : {kPictureI, kPictureP, kPictureB, kPictureBI}) {
    pic.type = t;
    CHECK(nvdec_vc1_ptype(pic) == uint32_t(t));
  }
  pic.skipped = true;
  CHECK(nvdec_vc1_ptype(pic) == 4);
  // PQDIFF and ABSPQ.
  NvTegraVc1Pqdiff d = nvdec_vc1_pqdiff(5, 6);
  CHECK(d.pqdiff == 0 && d.abspq == 0);
  d = nvdec_vc1_pqdiff(5, 12);
  CHECK(d.pqdiff == 6 && d.abspq == 0);
  d = nvdec_vc1_pqdiff(5, 13);
  CHECK(d.pqdiff == 7 && d.abspq == 13);
  d = nvdec_vc1_pqdiff(9, 3);
  CHECK(d.pqdiff == 7 && d.abspq == 3);
  // Buffer sizes.
  NvTegraVc1BufferSizes b = nvdec_vc1_buffer_sizes(120, 68);
  CHECK(b.history == 120u * 68 * 256 && b.scratch == 120u * 68 * 64 && b.history % 256 == 0 && b.scratch % 256 == 0);
  b = nvdec_vc1_buffer_sizes(256, 256);
  CHECK(b.history == 256u * 256 * 256 && b.scratch == 256u * 256 * 64);
  b = nvdec_vc1_buffer_sizes(257, 1);
  CHECK(b.history == 0 && b.scratch == 0);
  b = nvdec_vc1_buffer_sizes(0, 4);
  CHECK(b.history == 0);
}

void test_writer() {
  using namespace hardware::vc1;
  SequenceHeader seq;
  seq.valid = true;
  seq.profile = kAdvanced;
  seq.width = 1916;
  seq.height = 1080;
  seq.mb_width = 120;
  seq.mb_height = 68;
  seq.dquant = 1;
  seq.loop_filter = true;
  PictureHeader pic;
  pic.type = kPictureP;
  pic.pqindex = 7;
  pic.pq = 7;
  pic.dquantfrm = true;
  pic.dqprofile = kDqDoubleEdges;
  pic.dqsbedge = 3;
  pic.altpq = 20;
  pic.mv_mode = kMvIntensityComp;
  pic.mv_mode2 = kMvMixed;
  pic.ttmbf = true;
  pic.ttfrm = kTt4x8;
  vc1::OffloadPicture o;
  o.seq = &seq;
  o.pic = &pic;
  o.ic_forward = true;
  o.ic_scale = 33;
  o.ic_shift = 5;
  NvTegraVc1Setup setup;
  setup.surface = *nvdec_surface(120, 68);
  setup.stream_bytes = 1000;
  setup.slice_count = 3;
  setup.terminated = true;
  setup.buffers = nvdec_vc1_buffer_sizes(120, 68);
  std::vector<uint8_t> out(512, 0xEE);
  CHECK(nvdec_vc1_picture_setup(o, setup, ByteView(out.data(), out.size())));
  const auto word = [&](uint32_t at) { return le32(out, at); };
  CHECK(word(0x50) == 1000 && word(0x54) == 3 && word(0x58) == setup.buffers.scratch && word(0x13c) == setup.buffers.history);
  CHECK(out[0x60] == (1916 & 0xFF) && out[0x61] == (1916 >> 8) && out[0x64] == 3 && out[0x164] == 1 && out[0x4c] == 1 && out[0x37] == 0x0A);
  CHECK(word(0x80) == 1 && word(0xb4) == 7 && word(0xb8) == 20 && word(0xc0) == 1 && word(0xc4) == 0 && word(0xc8) == 3);
  CHECK(word(0xd4) == 4 && word(0xd8) == 0 && word(0x130) == 1 && word(0xdc) == 33 && word(0xe0) == 5 && word(0xf0) == 2);
  CHECK(word(0x140) == setup.surface.pitch && word(0x144) == setup.surface.pitch && le32(out, 0x160) == (1920u | 1088u << 16));
  CHECK(out[404] == 0xEE);   // nothing behind the structure
  // Refusals: a short buffer, an interlaced or skipped picture, a picture without headers.
  CHECK(!nvdec_vc1_picture_setup(o, setup, ByteView(out.data(), 403)));
  pic.fcm = kFcmFieldInterlace;
  CHECK(!nvdec_vc1_picture_setup(o, setup, ByteView(out.data(), out.size())));
  pic.fcm = kFcmFrameInterlace;
  CHECK(!nvdec_vc1_picture_setup(o, setup, ByteView(out.data(), out.size())));
  pic.fcm = kFcmProgressive;
  pic.skipped = true;
  CHECK(!nvdec_vc1_picture_setup(o, setup, ByteView(out.data(), out.size())));
  pic.skipped = false;
  vc1::OffloadPicture empty;
  CHECK(!nvdec_vc1_picture_setup(empty, setup, ByteView(out.data(), out.size())));
  // A value that does not fit its field (the frame width is 16 bits).
  seq.width = 70000;
  CHECK(!nvdec_vc1_picture_setup(o, setup, ByteView(out.data(), out.size())));
}

// --- streams

uint32_t g_offloaded = 0, g_skipped = 0, g_b = 0, g_ic = 0;

void check_stream(NvTegraSoc soc, const char* name) {
  Reference ref;
  if (!make_reference(name, &ref)) return;
  Rig rig(soc);
  CHECK(rig.started);
  rig.nvdec.reference = &ref.engine();
  uint32_t b = 0, ic = 0;
  for (const Vc1RefPicture& p : ref.engine()) {
    b += p.pic.type == vc1::kPictureB;
    ic += p.ic_forward;
  }
  printf("  %s: %zu pictures, %u skipped, %u B, %u compensated, %s\n", name, ref.engine().size(), ref.observer->skipped, b, ic,
         ref.offloadable ? "engine" : "CPU");
  {
    UniquePointer<IVideoDecoder> decoder = rig.decoder(ref.stream);
    CHECK(decoder.get() != nullptr);
    if (!decoder) return;
    CHECK(rig.power.users == 1 && rig.device.sessions() == 1 && decoder->codec() == VideoCodec::Vc1);
    const std::vector<Frame> frames = decode_all(*decoder, ref.stream.packets);
    const NvTegraVc1Decoder& d = vc1_of(decoder);
    const bool same = frames == ref.frames;
    if (!same) printf("  %s: %zu frames, the CPU decoder %zu\n", name, frames.size(), ref.frames.size());
    CHECK(same);
    if (ref.offloadable) {
      CHECK(d.engine_statistics().pictures == ref.engine().size() && d.engine_statistics().failed == 0 && d.engine_statistics().damaged == 0);
      CHECK(d.engine_statistics().missing_references == 0 && d.engine_statistics().cpu_sequences == 0 && d.skipped_pictures() == ref.observer->skipped);
      CHECK(rig.nvdec.executes == ref.engine().size() && decoder->statistics().errors == 0 && decoder->statistics().frames == frames.size());
      bool counted = true;
      for (uint32_t i = 0; i < rig.nvdec.picture_indices.size(); ++i) counted &= rig.nvdec.picture_indices[i] == i;
      CHECK(counted);
      ++g_offloaded;
      g_skipped += ref.observer->skipped;
      g_b += b;
      g_ic += ic;
    } else {
      CHECK(rig.nvdec.executes == 0 && d.engine_statistics().pictures == 0 && d.engine_statistics().failed == 0);
      // An interlaced stream is refused by accepts(); a range reduced one never reaches it.
      const SequenceHeaderOf& q = ref.engine()[0].seq;
      if (q.interlace && !q.rangered) CHECK(d.engine_statistics().cpu_sequences >= 1);
      if (q.rangered) CHECK(d.engine_statistics().cpu_sequences == 0);
    }
    expect_clean(rig);
  }
  CHECK(rig.power.users == 0 && rig.device.sessions() == 0);
}

void test_streams() {
  for (const char* s : {"sp_ipp", "simple_intra", "sm_intra", "sm_intra_lf", "sm_intra_nu", "sm_intra_q", "sm_ipp", "sm_ipp_nu", "sm_ipp_q", "sm_ipb",
                        "sm_ipb_f", "adv_intra", "adv_intra_lf", "adv_intra_odd", "adv_ipp", "adv_ipp_odd", "adv_ipb", "adv_skip", "adv_mix_a",
                        "adv_mix_b", "adv_mix_odd"})
    check_stream(NvTegraSoc::Tegra210, s);
  check_stream(NvTegraSoc::Tegra186, "adv_ipb");
  check_stream(NvTegraSoc::Tegra194, "sm_ipb");
  check_stream(NvTegraSoc::Tegra234, "adv_skip");
  // Streams the engine is not given: interlaced, range reduced, range mapped.
  for (const char* s : {"adv_fi_ipp", "adv_fi_b", "adv_fr_p", "adv_fr_b", "adv_il_ipb", "main_rr_ipp", "main_rr_ipb", "adv_rmap_il"})
    check_stream(NvTegraSoc::Tegra210, s);
  // Range mapping switched on by the entry point: the engine decodes, the CPU decoder maps the output.
  check_stream(NvTegraSoc::Tegra210, "adv_rmap_p");
  check_stream(NvTegraSoc::Tegra194, "adv_rmap_p");
  // The engine saw every kind of picture the document describes for progressive streams.
  CHECK(g_offloaded >= 20 && g_skipped > 0 && g_b > 0 && g_ic > 0);
  printf("  %u streams on the engine, %u skipped pictures, %u B pictures, %u compensated\n", g_offloaded, g_skipped, g_b, g_ic);
}

// BGRA out: the same pictures, converted.
void test_bgra_output() {
  Reference ref;
  if (!make_reference("adv_ipb", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.engine();
  UniquePointer<IVideoDecoder> decoder = rig.decoder(ref.stream, PixelFormat::Bgra8888);
  CHECK(decoder.get() != nullptr);
  if (!decoder) return;
  const std::vector<Frame> frames = decode_all(*decoder, ref.stream.packets);
  CHECK(frames.size() == ref.frames.size() && !frames.empty() && frames[0].bytes.size() == uint64_t{frames[0].width} * frames[0].height * 4);
  CHECK(decoder->output_format().pixel_format == PixelFormat::Bgra8888);
  expect_clean(rig);
}

// --- failures

void test_open_failures() {
  Reference ref;
  if (!make_reference("sm_ipb", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  CHECK(rig.device.can_decode(VideoCodec::Vc1));
  // A configuration the CPU decoder refuses (a STRUCT_C of the Complex profile; no size): nothing is kept.
  Stream junk = ref.stream;
  junk.struct_c[0] = 0x80;
  CHECK(rig.decoder(junk).get() == nullptr && rig.power.users == 0 && rig.device.sessions() == 0);
  Stream unsized = ref.stream;
  unsized.width = 0;
  CHECK(rig.decoder(unsized).get() == nullptr && rig.power.users == 0 && rig.device.sessions() == 0);
  rig.power.fail = true;
  CHECK(rig.decoder(ref.stream).get() == nullptr && !strcmp(rig.device.last_error(), "engine power") && rig.power.users == 0);
  rig.power.fail = false;
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* c = rig.host1x.acquire_channel()) taken.push_back(c);
  CHECK(rig.decoder(ref.stream).get() == nullptr && !strcmp(rig.device.last_error(), "no channel"));
  for (NvTegraChannel* c : taken) rig.host1x.release_channel(c);
  const uint64_t before = rig.board.arena.live_device_allocations();
  bool opened = false;
  for (uint32_t n = 0; n < 400 && !opened; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
    rig.board.arena.clear_failures();
    opened = d.get() != nullptr;
    if (!opened) CHECK(rig.power.users == 0 && rig.device.sessions() == 0 && rig.board.arena.live_device_allocations() == before);
  }
  CHECK(opened && rig.board.arena.live_device_allocations() == before);
}

// Memory runs out at every device allocation of the first pictures: those pictures fail (grey), nothing breaks or leaks; after a reset the stream
// decodes in full.
void test_out_of_memory() {
  Reference ref;
  if (!make_reference("adv_ipb", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  const uint64_t before = rig.board.arena.live_device_allocations();
  for (uint32_t n = 0; n < 8; ++n) {   // (the first picture allocates its surface, the history and scratch buffers, the data and the offsets)
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
    CHECK(d.get() != nullptr);
    if (!d) continue;
    rig.board.arena.fail_after(n, /*device_only=*/true);
    const std::vector<Frame> frames = decode_all(*d, ref.stream.packets);
    rig.board.arena.clear_failures();
    CHECK(vc1_of(d).engine_statistics().failed > 0 && d->statistics().errors >= vc1_of(d).engine_statistics().failed);
    CHECK(frames.size() == ref.frames.size());
    d->reset();
    const uint64_t pictures = vc1_of(d).engine_statistics().pictures;
    (void)decode_all(*d, ref.stream.packets);
    CHECK(vc1_of(d).engine_statistics().pictures == pictures + ref.engine().size());
    d.reset();
    CHECK(rig.board.arena.live_device_allocations() == before);
  }
  rig.nvdec.violations.clear();
}

void test_hang_and_errors() {
  Reference ref;
  if (!make_reference("sm_ipp", &ref)) return;
  {
    Rig rig(NvTegraSoc::Tegra210);
    rig.nvdec.skip_checks = true;
    UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
    CHECK(d.get() != nullptr);
    if (!d) return;
    rig.board.host1x.hang(FakeNvTegraVc1::kClass);
    std::vector<std::vector<uint8_t>> first(ref.stream.packets.begin(), ref.stream.packets.begin() + 2);
    const std::vector<Frame> grey = decode_all(*d, first);
    CHECK(vc1_of(d).engine_statistics().failed == 2 && vc1_of(d).engine_statistics().pictures == 0 && grey.size() == 2);
    rig.board.host1x.hang(FakeNvTegraVc1::kClass, false);
    d->reset();
    (void)decode_all(*d, ref.stream.packets);
    CHECK(vc1_of(d).engine_statistics().pictures == ref.engine().size() && vc1_of(d).engine_statistics().failed == 2);
    rig.nvdec.violations.clear();
    rig.board.host1x.clear_violations();
  }
  {
    Rig rig(NvTegraSoc::Tegra186);
    rig.nvdec.reference = &ref.engine();
    rig.nvdec.error_status = 0xdec20006;
    UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
    CHECK(d.get() != nullptr);
    if (!d) return;
    const std::vector<Frame> frames = decode_all(*d, ref.stream.packets);
    CHECK(frames == ref.frames && vc1_of(d).engine_statistics().damaged == ref.engine().size());
    CHECK(vc1_of(d).last_status().error_status == 0xdec20006 && d->statistics().errors == ref.engine().size());
    CHECK(!strcmp(nvdec_error_name(0xdec20006), "DEC_ERROR_VC1_DETECTED_VLD_FAILURE"));
    expect_clean(rig);
  }
}

// A reference the engine never decoded (its picture failed): replaced by the picture's own surface and counted.
void test_missing_reference() {
  Reference ref;
  if (!make_reference("adv_ipp", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.skip_checks = true;
  UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
  CHECK(d.get() != nullptr);
  if (!d) return;
  rig.board.host1x.hang(FakeNvTegraVc1::kClass);
  std::vector<std::vector<uint8_t>> first(ref.stream.packets.begin(), ref.stream.packets.begin() + 1);
  (void)decode_all(*d, first);
  rig.board.host1x.hang(FakeNvTegraVc1::kClass, false);
  std::vector<std::vector<uint8_t>> rest(ref.stream.packets.begin() + 1, ref.stream.packets.begin() + 3);
  (void)decode_all(*d, rest);
  CHECK(vc1_of(d).engine_statistics().failed == 1 && vc1_of(d).engine_statistics().missing_references >= 1);
  rig.nvdec.violations.clear();
  rig.board.host1x.clear_violations();
}

// Corrupted streams: nothing may reach outside its buffers, the decoder goes on.
void test_corrupted() {
  for (const char* name : {"adv_ipb", "sm_ipb"}) {
    Reference ref;
    if (!make_reference(name, &ref)) continue;
    Rig rig(NvTegraSoc::Tegra210);
    rig.nvdec.skip_checks = true;
    for (int seed = 1; seed <= 6; ++seed) {
      std::vector<std::vector<uint8_t>> bad = ref.stream.packets;
      uint32_t x = 0x9E3779B9u * uint32_t(seed);
      for (std::vector<uint8_t>& p : bad) {
        for (size_t i = 4 + seed % 3; i < p.size(); i += 29 + size_t(seed)) {
          x = x * 1664525u + 1013904223u;
          p[i] ^= uint8_t(1u << (x >> 29));
        }
        if (seed >= 5) p.resize(p.size() * size_t(seed - 3) / 4);
      }
      UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
      CHECK(d.get() != nullptr);
      if (!d) continue;
      (void)decode_all(*d, bad);
      for (const std::string& v : rig.nvdec.violations) {
        if (v.find("outside device memory") != std::string::npos) {
          printf("FAILED: corrupted %s %d: %s\n", name, seed, v.c_str());
          ++g_failed;
        }
      }
      rig.nvdec.violations.clear();
    }
    CHECK(rig.board.host1x.violations().empty());
  }
}

void test_shutdown_under_decoder() {
  Reference ref;
  if (!make_reference("adv_ipb", &ref)) return;
  Rig rig(NvTegraSoc::Tegra210);
  rig.nvdec.reference = &ref.engine();
  const uint64_t before = rig.board.arena.live_device_allocations();
  UniquePointer<IVideoDecoder> d = rig.decoder(ref.stream);
  CHECK(d.get() != nullptr);
  if (!d) return;
  std::vector<std::vector<uint8_t>> first(ref.stream.packets.begin(), ref.stream.packets.begin() + 3);
  (void)decode_all(*d, first);
  CHECK(rig.power.users == 1 && vc1_of(d).engine_statistics().pictures >= 2);
  rig.device.shutdown();
  CHECK(!rig.device.running() && rig.power.users == 0 && rig.board.arena.live_device_allocations() == before);
  VideoPacket p;
  p.data = ConstByteView(ref.stream.packets[3].data(), ref.stream.packets[3].size());
  CHECK(d->submit(p) == SubmitResult::Invalid);
  VideoFrame f;
  CHECK(!d->receive(&f));
  d.reset();
  CHECK(rig.power.users == 0);
  expect_clean(rig);
}

}  // namespace

int main() {
  test_tables();
  test_mappings();
  test_writer();
  test_streams();
  test_bgra_output();
  test_open_failures();
  test_out_of_memory();
  test_hang_and_errors();
  test_missing_reference();
  test_corrupted();
  test_shutdown_under_decoder();
  if (g_failed) {
    printf("NvTegraVc1Test: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraVc1Test: all passed\n");
  return 0;
}
