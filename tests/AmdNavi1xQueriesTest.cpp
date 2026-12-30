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

// Host test of Navi1x.md 11.13 queries, streamout and binning: DB_COUNT_CONTROL for every query kind and every refusal, the sampling
// EVENT_WRITEs word by word (event numbers and indices of the document), the occlusion buffer (preset of harvested backends, the sum,
// "not written yet", short buffers, every truncated length), the pipeline statistics (order, NGG mask, out-of-range samples), the
// bottom-of-pipe timestamp, the streamout begin and end streams word by word (flush, buffer registers, STRMOUT_BUFFER_UPDATE from the
// packet and from memory, the enables, the filled size and the cleared sizes) with every invalid binding and a writer without room
// writing nothing, the streamout statistics, and PA_SC_BINNER_CNTL_0 for rules 1-4 with bin sizes worked out by hand from the tag
// budgets.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xBinning.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xQueries.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kWords = 96;
constexpr uint32_t kFill = 0xA5A5A5A5;

struct Stream {
  uint32_t buffer[kWords];
  ac::AmdCorePm4Writer writer;
  explicit Stream(uint32_t size = kWords) : buffer{}, writer(ArrayView<uint32_t>(buffer, size), ac::CpGeneration::kGfx10) {
    for (uint32_t& w : buffer) w = kFill;
  }
  bool is(std::initializer_list<uint32_t> words) const {
    if (!writer.ok() || writer.written() != words.size()) return false;
    uint32_t i = 0;
    for (uint32_t w : words) {
      if (buffer[i++] != w) {
        printf("  word %u: 0x%08X\n", i - 1, buffer[i - 1]);
        return false;
      }
    }
    return i == kWords || buffer[i] == kFill;
  }
  bool refused() const { return !writer.ok() && writer.written() == 0 && buffer[0] == kFill; }
};

constexpr uint32_t hdr(uint32_t opcode, uint32_t count) { return 3u << 30 | count << 16 | opcode << 8; }

void put64(uint8_t* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t get64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= uint64_t{p[i]} << (8 * i);
  return v;
}

void test_db_count_control() {
  OcclusionState s;
  CHECK(db_count_control(s).has_value() && *db_count_control(s) == 0);
  s.active = true;
  s.samples = 4;
  // ZPASS_ENABLE 1 << 8, SLICE_EVEN 1 << 24, SLICE_ODD 1 << 28, SAMPLE_RATE 2 << 4, PERFECT 1 << 1, DISABLE_CONSERVATIVE 1 << 2.
  CHECK(*db_count_control(s) == 0x11000126u);
  s.samples = 1;
  s.exact = false;
  CHECK(*db_count_control(s) == 0x11000104u);   // boolean, depth test and writes on: not perfect
  s.conservative = true;
  CHECK(*db_count_control(s) == 0x11000100u);   // conservative boolean
  s.conservative = false;
  s.depth_test = false;
  CHECK(*db_count_control(s) == 0x11000106u);   // depth test off: perfect
  s.depth_test = true;
  s.depth_write = false;
  CHECK(*db_count_control(s) == 0x11000104u);   // colour still written
  s.colour_write = false;
  CHECK(*db_count_control(s) == 0x11000106u);   // nothing written: perfect
  s.samples = 16;
  CHECK(*db_count_control(s) == 0x11000146u);
  for (uint32_t bad : {0u, 3u, 6u, 32u}) {
    s.samples = bad;
    CHECK(!db_count_control(s).has_value());
  }
  s.samples = 1;
  s.exact = true;
  s.conservative = true;
  CHECK(!db_count_control(s).has_value());
}

void test_sample_events() {
  {
    Stream s;
    emit_occlusion_begin(s.writer, 0x123456789000ull);
    CHECK(s.is({hdr(0x46, 2), 21u | 1u << 8, 0x56789000u, 0x1234u}));
  }
  {
    Stream s;
    emit_occlusion_end(s.writer, 0x1000);
    CHECK(s.is({hdr(0x46, 2), 21u | 1u << 8, 0x1008u, 0}));
  }
  {
    Stream s;
    emit_pipeline_statistics(s.writer, 0x2000);
    CHECK(s.is({hdr(0x46, 2), 30u | 2u << 8, 0x2000u, 0}));
  }
  {
    Stream s;
    emit_streamout_statistics(s.writer, 0, 0x3000);
    CHECK(s.is({hdr(0x46, 2), 32u | 3u << 8, 0x3000u, 0}));
  }
  for (uint32_t stream = 1; stream < 4; ++stream) {
    Stream s;
    emit_streamout_statistics(s.writer, stream, 0x3000);
    CHECK(s.is({hdr(0x46, 2), stream | 3u << 8, 0x3000u, 0}));
  }
  CHECK(!sample_event_index(7).has_value() && !sample_event_index(40).has_value() && *sample_event_index(2) == 3);
  {
    Stream s;
    emit_streamout_statistics(s.writer, 4, 0x3000);
    CHECK(s.refused());
  }
  {
    Stream s;
    emit_sample_event(s.writer, DispatchQueue::kCompute, 30, 0x1000);
    CHECK(s.refused());
  }
  {
    Stream s;
    emit_sample_event(s.writer, DispatchQueue::kGraphics, 7, 0x1000);   // CS_PARTIAL_FLUSH does not sample
    CHECK(s.refused());
  }
  for (uint64_t bad : {uint64_t{0x1004}, uint64_t{1} << 48, ~uint64_t{0}}) {
    Stream s;
    emit_sample_event(s.writer, DispatchQueue::kGraphics, 21, bad);
    CHECK(s.refused());
    Stream t;
    emit_occlusion_end(t.writer, bad);
    CHECK(t.refused());
  }
  {
    Stream s(3);
    emit_occlusion_begin(s.writer, 0x1000);
    CHECK(s.refused());
  }
}

void test_occlusion_buffer() {
  uint8_t buffer[64 + 8];
  for (uint8_t& b : buffer) b = 0xEE;
  CHECK(occlusion_buffer_bytes(4) == 64 && occlusion_buffer_bytes(0) == 0 && occlusion_buffer_bytes(33) == 0 &&
        occlusion_buffer_bytes(32) == 512);
  CHECK(preset_occlusion_buffer(ArrayView<uint8_t>(buffer), 4, 0b1011));
  for (uint32_t rb = 0; rb < 4; ++rb) {
    const uint64_t want = rb == 2 ? kOcclusionWritten : 0;
    CHECK(get64(buffer + 16 * rb) == want && get64(buffer + 16 * rb + 8) == want);
  }
  CHECK(buffer[64] == 0xEE);   // nothing past the backends
  CHECK(!preset_occlusion_buffer(ArrayView<uint8_t>(buffer, 63), 4, 0xF));
  CHECK(!preset_occlusion_buffer(ArrayView<uint8_t>(buffer), 4, 0x10));
  CHECK(!preset_occlusion_buffer(ArrayView<uint8_t>(buffer), 0, 0));
  CHECK(!preset_occlusion_buffer(ArrayView<uint8_t>(buffer), 33, 1));
  // Not written yet.
  CHECK(!occlusion_result(ArrayView<const uint8_t>(buffer), 4).has_value());
  put64(buffer + 0, kOcclusionWritten | 10);
  put64(buffer + 8, kOcclusionWritten | 25);
  put64(buffer + 16, kOcclusionWritten | 100);
  put64(buffer + 24, kOcclusionWritten | 100);
  put64(buffer + 48, kOcclusionWritten | 5);
  CHECK(!occlusion_result(ArrayView<const uint8_t>(buffer), 4).has_value());   // rb 3 end missing
  put64(buffer + 56, kOcclusionWritten | 9);
  const Optional<uint64_t> r = occlusion_result(ArrayView<const uint8_t>(buffer), 4);
  CHECK(r.has_value() && *r == 19);
  for (uint32_t n = 0; n < 64; ++n) CHECK(!occlusion_result(ArrayView<const uint8_t>(buffer, n), 4).has_value());
}

void test_pipeline_statistics() {
  uint8_t buffer[2 * kPipelineStatBytes + 8] = {};
  for (uint32_t i = 0; i < kPipelineStatCount; ++i) {
    put64(buffer + 8 * i, 1000 + i);
    put64(buffer + kPipelineStatBytes + 8 + 8 * i, 1000 + i + 3 * (i + 1));
  }
  const Optional<PipelineStatistics> r =
      pipeline_statistics_result(ArrayView<const uint8_t>(buffer), 0, kPipelineStatBytes + 8, false);
  CHECK(r.has_value() && r->valid_mask == 0x7FF);
  for (uint32_t i = 0; i < kPipelineStatCount; ++i) CHECK(r->counter[i] == 3 * (i + 1));
  CHECK((*r)[PipelineStat::kPsInvocations] == 3 && (*r)[PipelineStat::kCsInvocations] == 33 && (*r)[PipelineStat::kIaVertices] == 24);
  const Optional<PipelineStatistics> n = pipeline_statistics_result(ArrayView<const uint8_t>(buffer), 0, kPipelineStatBytes + 8, true);
  CHECK(n.has_value() && n->valid_mask == 0x7CF && (*n)[PipelineStat::kGsInvocations] == 0 && (*n)[PipelineStat::kGsPrimitives] == 0 &&
        (*n)[PipelineStat::kVsInvocations] == 12 && (*n)[PipelineStat::kIaPrimitives] == 21);
  CHECK(!pipeline_statistics_result(ArrayView<const uint8_t>(buffer), 0, kPipelineStatBytes + 9, false).has_value());
  CHECK(!pipeline_statistics_result(ArrayView<const uint8_t>(buffer), ~uint64_t{0}, 0, false).has_value());
  CHECK(!pipeline_statistics_result(ArrayView<const uint8_t>(buffer, 87), 0, 0, false).has_value());
}

void test_timestamp() {
  {
    Stream s;
    emit_timestamp(s.writer, 0xABCD00001000ull);
    CHECK(s.is({hdr(0x49, 6), 40u | 5u << 8, 3u << 29, 0x00001000u, 0xABCDu, 0, 0, 0}));
  }
  for (uint64_t bad : {uint64_t{0x1004}, uint64_t{1} << 48}) {
    Stream s;
    emit_timestamp(s.writer, bad);
    CHECK(s.refused());
  }
  Stream s(7);
  emit_timestamp(s.writer, 0x1000);
  CHECK(s.refused());
}

StreamoutSetup two_buffers() {
  StreamoutSetup setup;
  setup.buffers[0] = {true, 16, 1024, 16, false, 0x3000};
  setup.buffers[2] = {true, 0, 64, 8, true, 0x2000};
  setup.stream_buffers[0] = 0b0001;
  setup.stream_buffers[1] = 0b0100;
  return setup;
}

// The flush of step 1: WRITE_DATA 0 to CP_STRMOUT_CNTL (dword 0xC03F), SO_VGTSTREAMOUT_FLUSH, WAIT_REG_MEM on the register for bit 0.
#define FLUSH hdr(0x37, 3), 0u, 0xC03Fu, 0u, 0u, hdr(0x46, 0), 31u, hdr(0x3C, 5), 3u, 0xC03Fu, 0u, 1u, 1u, 4u

void test_streamout() {
  {
    Stream s;
    emit_streamout_flush(s.writer);
    CHECK(s.is({FLUSH}));
  }
  const StreamoutSetup setup = two_buffers();
  const Optional<StreamoutConfig> c = streamout_config(setup);
  CHECK(c.has_value() && c->strmout_config == 0xF && c->buffer_config == 0x41);
  CHECK(streamout_begin_words(setup).has_value() && *streamout_begin_words(setup) == 38);
  CHECK(streamout_end_words(setup).has_value() && *streamout_end_words(setup) == 14 + 2 * 9);
  {
    Stream s;
    emit_streamout_begin(s.writer, setup);
    CHECK(s.is({FLUSH,
                // buffer 0: SIZE_0 = (16 + 1024) / 4, VTX_STRIDE_0 = 4; update from the packet: offset 4 dwords
                hdr(0x69, 2), 0x2B4u, 260u, 4u, hdr(0x34, 4), 0x80u, 0u, 0u, 4u, 0u,
                // buffer 2: SIZE_2 = 16, VTX_STRIDE_2 = 2; update from memory at 0x2000
                hdr(0x69, 2), 0x2BCu, 16u, 2u, hdr(0x34, 4), 0x284u, 0u, 0u, 0x2000u, 0u,
                // VGT_STRMOUT_CONFIG, VGT_STRMOUT_BUFFER_CONFIG
                hdr(0x69, 2), 0x2E5u, 0xFu, 0x41u}));
  }
  {
    Stream s;
    emit_streamout_end(s.writer, setup);
    CHECK(s.is({FLUSH, hdr(0x34, 4), 0x007u, 0x3000u, 0u, 0u, 0u, hdr(0x69, 1), 0x2B4u, 0u,
                hdr(0x34, 4), 0x207u, 0x2000u, 0u, 0u, 0u, hdr(0x69, 1), 0x2BCu, 0u}));
  }
  {
    // A primitives-generated query with no buffers: the streams are enabled, no buffer is.
    StreamoutSetup q;
    q.primitives_generated_query = true;
    const Optional<StreamoutConfig> qc = streamout_config(q);
    CHECK(qc.has_value() && qc->strmout_config == 0xF && qc->buffer_config == 0);
    Stream s;
    emit_streamout_begin(s.writer, q);
    CHECK(s.is({FLUSH, hdr(0x69, 2), 0x2E5u, 0xFu, 0u}));
    StreamoutSetup off;
    CHECK(streamout_config(off)->strmout_config == 0);
  }
  // Every invalid setup writes nothing.
  StreamoutSetup bad[7];
  for (StreamoutSetup& b : bad) b = two_buffers();
  bad[0].stream_buffers[2] = 0b0010;                // buffer 1 not bound
  bad[1].buffers[0].stride = 18;                    // not a multiple of 4
  bad[2].buffers[0].offset = 0xFFFFFFF0u;           // offset + size wraps
  bad[3].buffers[0].stride = 4096;                  // VTX_STRIDE is 10 bits of dwords
  bad[4].buffers[2].filled_size_address = 0x2002;   // append from an unaligned address
  bad[5].buffers[0].size = 6;
  bad[6].stream_buffers[3] = 0x10;                  // no buffer 4
  for (const StreamoutSetup& b : bad) {
    Stream s;
    emit_streamout_begin(s.writer, b);
    CHECK(s.refused() && !streamout_config(b).has_value() && !streamout_begin_words(b).has_value());
  }
  {
    StreamoutSetup b = two_buffers();
    b.buffers[0].filled_size_address = 0;   // the end has nowhere to store the filled size... 0 is a valid address
    CHECK(streamout_end_words(b).has_value());
    b.buffers[0].filled_size_address = uint64_t{1} << 48;
    Stream s;
    emit_streamout_end(s.writer, b);
    CHECK(s.refused());
  }
  for (uint32_t room = 0; room < 38; ++room) {
    Stream s(room);
    emit_streamout_begin(s.writer, setup);
    CHECK(s.refused());
  }
  for (uint32_t room = 0; room < 32; ++room) {
    Stream s(room);
    emit_streamout_end(s.writer, setup);
    CHECK(s.refused());
  }
  {
    // An already failed writer stays failed and untouched.
    Stream s;
    s.writer.refuse();
    emit_streamout_begin(s.writer, setup);
    CHECK(s.refused());
  }
}

void test_streamout_statistics() {
  uint8_t buffer[40] = {};
  put64(buffer + 8, 10);
  put64(buffer + 16, 10);
  put64(buffer + 24, 15);
  put64(buffer + 32, 17);
  const Optional<StreamoutStatistics> r = streamout_statistics_result(ArrayView<const uint8_t>(buffer), 8);
  CHECK(r.has_value() && r->primitives_written == 5 && r->primitives_needed == 7 && r->overflow());
  put64(buffer + 32, 15);
  CHECK(!streamout_statistics_result(ArrayView<const uint8_t>(buffer), 8)->overflow());
  CHECK(!streamout_statistics_result(ArrayView<const uint8_t>(buffer), 9).has_value());
  for (uint32_t n = 0; n < 32; ++n) CHECK(!streamout_statistics_result(ArrayView<const uint8_t>(buffer, n), 0).has_value());
}

// --- binning ------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kCommon = 1u << 18 | 63u << 19 | 1u << 27 | 1u << 28;   // start-of-prim off, 63 FPOVs, optimal, flush

BinningState navi10() {
  BinningState s;
  s.render_backends = 16;
  s.tcc_blocks = 16;
  s.colour_bytes_per_pixel[0] = 4;
  return s;
}

void test_bin_fields() {
  CHECK(*bin_size_fields({128, 64}) == (2u << 4 | 1u << 7));
  CHECK(*bin_size_fields({16, 16}) == (1u << 2 | 1u << 3));
  CHECK(*bin_size_fields({512, 32}) == (4u << 4 | 0u << 7));
  CHECK(!bin_size_fields({1024, 64}).has_value() && !bin_size_fields({48, 64}).has_value() && !bin_size_fields({128, 8}).has_value());
}

void test_binning() {
  {
    // Rule 1: binning off, 128 x 128 for a 4-byte target.
    BinningState s = navi10();
    s.binning = false;
    CHECK(*binner_cntl_0(s) == (2u | 2u << 4 | 2u << 7 | kCommon));
    s.colour_bytes_per_pixel[1] = 8;   // the smallest is still 4
    CHECK(*binner_cntl_0(s) == (2u | 2u << 4 | 2u << 7 | kCommon));
    s.colour_bytes_per_pixel[0] = 0;   // only an 8-byte target: 64 high
    CHECK(*binner_cntl_0(s) == (2u | 2u << 4 | 1u << 7 | kCommon));
    s.bottom_edge_rule = true;
    CHECK(*binner_cntl_0(s) == (2u | 2u << 4 | 1u << 7 | (kCommon & ~(1u << 27))));
    BinningState none = navi10();
    none.binning = false;
    none.colour_bytes_per_pixel[0] = 0;
    CHECK(*binner_cntl_0(none) == (2u | 2u << 4 | 2u << 7 | kCommon));
  }
  {
    // Rule 2 needs all five conditions.
    BinningState s = navi10();
    s.ps_can_kill = s.early_depth = s.depth_bound = s.depth_write = true;
    CHECK(binning_forced_off(s) && (*binner_cntl_0(s) & 3u) == 2);
    BinningState t = s;
    t.render_backends = 4;
    CHECK(!binning_forced_off(t));
    t = s;
    t.ps_can_kill = false;
    CHECK(!binning_forced_off(t));
    t = s;
    t.early_depth = false;
    CHECK(!binning_forced_off(t));
    t = s;
    t.depth_write = false;
    CHECK(!binning_forced_off(t) && (*binner_cntl_0(t) & 3u) == 0);
  }
  {
    // Rule 3/4, Navi 10 (16 backends, 16 channels): colour budget 31 x 16384 = 507904 / 4 = 126976 -> 2^16 -> 256 x 256; depth with test and
    // stencil: 312 x 1024 = 319488 / 6 = 53248 -> 2^15 -> 256 x 128, the smaller area.
    BinningState s = navi10();
    s.depth_bound = s.depth_test = s.stencil_test = true;
    CHECK(colour_bin_size(s)->width == 256 && colour_bin_size(s)->height == 256);
    CHECK(depth_bin_size(s)->width == 256 && depth_bin_size(s)->height == 128);
    CHECK(*binner_cntl_0(s) == (0u | 3u << 4 | 2u << 7 | kCommon));
    s.depth_bound = false;   // no depth buffer: 512 x 512
    CHECK(depth_bin_size(s)->width == 512 && depth_bin_size(s)->height == 512);
    CHECK(*binner_cntl_0(s) == (0u | 3u << 4 | 3u << 7 | kCommon));
    s.bottom_edge_rule = true;
    CHECK(*binner_cntl_0(s) == (0u | 3u << 4 | 3u << 7 | (kCommon & ~(1u << 27))));
  }
  {
    // 4x MSAA with FMASK: colour cost 4 x 2 = 8 -> 63488 -> 2^15 -> 256 x 128; FMASK 44 x 4096 = 180224 / 1 -> 2^17 -> 512 x 256 (larger).
    BinningState s = navi10();
    s.fragments = s.samples = 4;
    s.colour_fmask[0] = true;
    CHECK(colour_bin_size(s)->width == 256 && colour_bin_size(s)->height == 128);
    // 8x with sample shading, four 16-byte targets: 4 x 16 x 8 = 512 -> 992 -> 2^9 -> 32 x 16, raised to 128 x 64; FMASK 4 x 4 = 16
    // -> 11264 -> 2^13 -> 128 x 64 (not smaller).
    BinningState t = navi10();
    t.fragments = t.samples = 8;
    t.sample_shading = true;
    for (uint32_t i = 0; i < 4; ++i) {
      t.colour_bytes_per_pixel[i] = 16;
      t.colour_fmask[i] = true;
    }
    CHECK(colour_bin_size(t)->width == 128 && colour_bin_size(t)->height == 64);
    // FMASK smaller than colour: one 1-byte target, 2 fragments, 16 samples: colour 2 -> 253952 -> 2^17 -> 512 x 256; FMASK table[1][4]
    // = 4 -> 45056 -> 2^15 -> 256 x 128.
    BinningState f = navi10();
    f.colour_bytes_per_pixel[0] = 1;
    f.fragments = 2;
    f.samples = 16;
    f.colour_fmask[0] = true;
    CHECK(colour_bin_size(f)->width == 256 && colour_bin_size(f)->height == 128);
    f.colour_fmask[0] = false;
    CHECK(colour_bin_size(f)->width == 512 && colour_bin_size(f)->height == 256);
    // 8-sample depth with test only: 40 -> 7987 -> 2^12 -> 64 x 64, raised to 128 x 64.
    BinningState d = navi10();
    d.depth_bound = d.depth_test = true;
    d.depth_samples = 8;
    CHECK(depth_bin_size(d)->width == 128 && depth_bin_size(d)->height == 64);
  }
  {
    // p = max(backends, channels): 4 backends, 16 channels: (31 x 4 / 16) x (1024 x 16) = 7 x 16384 = 114688 / 4 -> 2^14 -> 128 x 128.
    BinningState s = navi10();
    s.render_backends = 4;
    CHECK(colour_bin_size(s)->width == 128 && colour_bin_size(s)->height == 128);
    // No colour target: cost 1 -> 2^18 on Navi 10 -> 512 x 512.
    BinningState n = navi10();
    n.colour_bytes_per_pixel[0] = 0;
    CHECK(colour_bin_size(n)->width == 512 && colour_bin_size(n)->height == 512);
  }
  {
    BinningState s = navi10();
    s.render_backends = 0;
    CHECK(!binner_cntl_0(s).has_value() && !colour_bin_size(s).has_value() && !depth_bin_size(s).has_value());
    s = navi10();
    s.fragments = 3;
    CHECK(!binner_cntl_0(s).has_value());
    s = navi10();
    s.fragments = 8;
    s.samples = 4;
    CHECK(!binner_cntl_0(s).has_value());
    s = navi10();
    s.samples = 32;
    CHECK(!binner_cntl_0(s).has_value());
    s = navi10();
    s.depth_samples = 0;
    CHECK(!binner_cntl_0(s).has_value());
  }
}

}  // namespace

int main() {
  test_db_count_control();
  test_sample_events();
  test_occlusion_buffer();
  test_pipeline_statistics();
  test_timestamp();
  test_streamout();
  test_streamout_statistics();
  test_bin_fields();
  test_binning();
  if (g_failed != 0) {
    printf("AmdNavi1xQueriesTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xQueriesTest: all checks passed\n");
  return 0;
}
