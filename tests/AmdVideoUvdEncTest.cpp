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

// Host tests of the UVD-ENC H.265 encode sessions (AmdVideoUvdEncSession; docs/Hardware/AMD/VideoCodecs.md 1.3, 8.3, 9.3, 10.5, 10.6,
// VideoCodecs.EncodeCommands.md parts 1 to 3) against the UVD-ENC model of FakeAmdVideoVcnEncodeEngine: the slice-header instruction
// mapping, the begin / encode / destroy tasks as the engine reads them, the reconstructed slots and references, the quantiser updates,
// the feedback, the pictures decoded by the CPU's H.265 decoder, the failure paths (a stalled engine, no output, a failed or malformed
// feedback, refused configurations, a held lease), the engine's enable rules (chip, firmware, capability table, ring, memory, self-test)
// and AmdVideoUvdCodecDevice handing H.265 sessions to the engine.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoVcnEncodeEngine.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdEncSession.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using namespace hardware::amd_video::encode;
using drivertest::FakeAmdVideoVcnEncodeEngine;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr reg::Reg kRptr{0x100, 0, false}, kWptr{0x101, 0, false};

struct FakeMapper final : IRegisterMapper {
  uint8_t* host = nullptr;
  uint64_t physical_base = 0, size = 0;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical < physical_base || length > size || physical - physical_base > size - length) return false;
    *region = MmioRegion(reinterpret_cast<uint64_t>(host + (physical - physical_base)), length);
    return true;
  }
};

constexpr uint32_t kUvd = FakeAmdVideoVcnEncodeEngine::kUvdEnc;

struct Rig {
  static constexpr uint64_t kGpuBase = 0x4'0000'0000ull, kPhysicalBase = 0xE000'0000ull;
  drivertest::DmaArena arena{64ull << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing ring;
  AmdVideoRegisterPort port{regs, kRptr, kWptr};
  std::unique_ptr<FakeAmdVideoVcnEncodeEngine> engine;
  std::vector<uint8_t> work;
  FakeMapper mapper;
  AmdVcnWorkMemory memory;
  bool wedged = false;

  explicit Rig(RingFlavor flavor = RingFlavor::UvdEncode, uint64_t work_bytes = 24ull << 20) : work(work_bytes) {
    AmdVideoRingSetup s;
    s.flavor = flavor;
    s.kind = RingKind::Encode;
    s.ring_bytes = 4096;
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    ring.attach(&port, nullptr);
    engine = std::make_unique<FakeAmdVideoVcnEncodeEngine>(mmio, kRptr.dword * 4, kUvd, ring.contents().data(), ring.dwords());
    engine->memory = [this](uint64_t gpu, uint64_t bytes) { return translate(gpu, bytes); };
    mmio.define(kWptr.dword * 4).on_write([this](uint64_t value) { engine->kick(static_cast<uint32_t>(value)); });
    mapper.host = work.data();
    mapper.physical_base = kPhysicalBase;
    mapper.size = work.size();
    CHECK(memory.configure(&mapper, kGpuBase, kPhysicalBase, work.size()));
  }
  uint8_t* translate(uint64_t gpu, uint64_t bytes) {
    if (gpu < kGpuBase || bytes > work.size() || gpu - kGpuBase > work.size() - bytes) return nullptr;
    return work.data() + (gpu - kGpuBase);
  }
  AmdVideoUvdEncTarget target() {
    AmdVideoUvdEncTarget t;
    t.ring = &ring;
    t.time = &time;
    t.memory = &memory;
    t.wedged = &wedged;
    return t;
  }
  AmdVideoUvdEncConfig engine_config(Chip chip, uint32_t firmware) {
    AmdVideoUvdEncConfig c;
    c.chip = chip;
    c.firmware.stored = firmware;
    c.ring = &ring;
    c.mapper = &mapper;
    c.work_gpu = kGpuBase;
    c.work_physical = kPhysicalBase;
    c.work_bytes = work.size();
    return c;
  }
};

EncoderConfig config(uint32_t w, uint32_t h, uint32_t interval, VideoCodec codec = VideoCodec::Hevc) {
  EncoderConfig c;
  c.codec = codec;
  c.width = w;
  c.height = h;
  c.input = PixelFormat::I420;
  c.quality = 75;
  c.keyframe_interval = interval;
  return c;
}

using F = FakeAmdVideoVcnEncodeEngine;

// --- the slice-header packet in the UVD-ENC form

void test_slice_header() {
  for (bool idr : {true, false}) {
    HevcSliceParams p;
    p.idr = idr;
    p.pic_order_cnt = idr ? 0 : 3;
    VcnEncSliceHeader vcn;
    CHECK(hevc_slice_header(p, &vcn));
    UvdEncSliceHeader uvd;
    CHECK(uvd_enc_slice_header(vcn, &uvd));
    for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(uvd.header_template[i], vcn.header_template[i]);
    bool first = false, qp = false, segment = false, copy = false;
    for (uint32_t i = 0; i < 16; ++i) {
      CHECK_EQ(uvd.num_bits[i], vcn.num_bits[i]);
      const uint32_t expected = vcn.instruction[i] == kRencodeHeaderInstructionEnd ? 0u
                                : vcn.instruction[i] == kRencodeHeaderInstructionCopy ? 2u
                                : vcn.instruction[i] == kRencodeHevcHeaderInstructionDependentSliceEnd ? 1u
                                : vcn.instruction[i] == kRencodeHevcHeaderInstructionFirstSlice ? 3u
                                : vcn.instruction[i] == kRencodeHevcHeaderInstructionSliceSegment ? 4u
                                : vcn.instruction[i] == kRencodeHevcHeaderInstructionSliceQpDelta ? 5u : 0xFFu;
      CHECK_EQ(uvd.instruction[i], expected);
      first = first || uvd.instruction[i] == 3;
      qp = qp || uvd.instruction[i] == 5;
      segment = segment || uvd.instruction[i] == 4;
      copy = copy || uvd.instruction[i] == 2;
    }
    CHECK(first && qp && segment && copy);
  }
  // Refusals: an instruction UVD-ENC does not have, an entry after END, no END at all.
  HevcSliceParams p;
  p.idr = true;
  VcnEncSliceHeader vcn;
  CHECK(hevc_slice_header(p, &vcn));
  UvdEncSliceHeader uvd;
  uvd.instruction[0] = 77;
  VcnEncSliceHeader bad = vcn;
  bad.instruction[1] = kRencodeHevcHeaderInstructionSaoEnable;
  CHECK(!uvd_enc_slice_header(bad, &uvd));
  CHECK_EQ(uvd.instruction[0], 77);   // nothing written
  bad = vcn;
  bad.instruction[15] = kRencodeHeaderInstructionCopy;
  bad.num_bits[15] = 1;
  CHECK(!uvd_enc_slice_header(bad, &uvd));
  bad = vcn;
  bad.num_bits[15] = 3;   // END with bits
  CHECK(!uvd_enc_slice_header(bad, &uvd));
  bad = vcn;
  for (uint32_t i = 0; i < 16; ++i) {
    bad.instruction[i] = kRencodeHeaderInstructionCopy;
    bad.num_bits[i] = 1;
  }
  CHECK(!uvd_enc_slice_header(bad, &uvd));
  bad = vcn;
  bad.instruction[2] = kRencodeH264HeaderInstructionFirstMb;
  CHECK(!uvd_enc_slice_header(bad, &uvd));
}

// --- sessions

const std::vector<uint32_t> kBeginIds = {F::kUvdSessionInfo,   F::kUvdTaskInfo,     F::kUvdOpInit,       F::kUvdSessionInit,
                                         F::kUvdSliceControl,  F::kUvdSpecMisc,     F::kUvdDeblocking,   F::kUvdLayerControl,
                                         F::kUvdRcSessionInit, F::kUvdQuality,      F::kUvdLayerSelect,  F::kUvdRcLayerInit,
                                         F::kUvdLayerSelect,   F::kUvdRcPerPic,     F::kUvdOpInitRc,     F::kUvdOpInitRcVbv};

std::vector<uint32_t> picture_ids(bool rc_change) {
  std::vector<uint32_t> v = {F::kUvdSessionInfo, F::kUvdTaskInfo};
  if (rc_change) v.insert(v.end(), {F::kUvdLayerSelect, F::kUvdRcPerPic});
  v.insert(v.end(), {F::kUvdLayerSelect, F::kUvdSliceHeader, F::kUvdEncodeParams, F::kUvdCtx, F::kUvdBitstream, F::kUvdFeedback,
                     F::kUvdIntraRefresh, 0x08000007u, F::kUvdOpEncode});
  return v;
}

void test_session(uint32_t W, uint32_t H, uint32_t aligned_w, uint32_t aligned_h) {
  Rig rig;
  drivertest::DmaArena source_arena{8ull << 20};
  VideoFrameBuffer source(source_arena);
  CHECK(source.allocate({W, H, PixelFormat::I420}));
  H265Decoder decoder(rig.arena);
  constexpr uint32_t kPictures = 6, kInterval = 4;
  {
    AmdVideoUvdEncEncoder session(rig.arena, rig.target(), config(W, H, kInterval));
    CHECK(session.prepare());
    CHECK(!session.prepare());   // prepared once
    CHECK(!session.session_open());
    CHECK_EQ(session.quantiser_i(), 51 - 75 * 36 / 100);
    CHECK_EQ(session.quantiser_p(), session.quantiser_i() + 2);
    const uint32_t pitch = static_cast<uint32_t>(align_up(align_up(aligned_w, 64), 256));
    CHECK_EQ(session.dpb_pitch(), pitch);
    const uint64_t rows = align_up(aligned_h, 64) > 256 ? align_up(aligned_h, 64) : 256;
    const uint64_t luma = align_up(uint64_t{pitch} * rows, 256);
    CHECK_EQ(session.dpb_slot_luma(1), luma + align_up(luma / 2, 256));
    for (uint32_t i = 0; i < kPictures; ++i) {
      paint_encode_test_picture(source, W, H, i);
      VideoPacket packet;
      CHECK(session.submit(source.frame(int64_t{i} * 1000, true)) == SubmitResult::Accepted);
      CHECK(session.submit(source.frame(0, true)) == SubmitResult::Full);
      CHECK(session.receive(&packet));
      const bool idr = i % kInterval == 0;
      CHECK(packet.keyframe == idr);
      CHECK_EQ(packet.pts_us, int64_t{i} * 1000);
      VideoFrame out;
      CHECK(decoder.decode(packet.data, packet.pts_us));
      if (!decoder.receive(&out)) {
        decoder.flush();
        CHECK(decoder.receive(&out));
      }
      CHECK_EQ(out.format.width, W);
      CHECK_EQ(out.format.height, H);
      if (out.format.width != W || out.format.height != H || out.plane[0] == nullptr) continue;
      const uint32_t error = static_cast<uint32_t>(encode_luma_error(source.frame(0, true), out, W, H));
      if (error > AmdVideoUvdEncEngine::kMaxSelfTestError) printf("  picture %u: error %u\n", i, error);
      CHECK(error <= AmdVideoUvdEncEngine::kMaxSelfTestError);
      CHECK(!session.receive(&packet));
    }
    CHECK(session.session_open());
    CHECK_EQ(session.pictures_encoded(), kPictures);
    CHECK_EQ(session.statistics().frames, kPictures);
    CHECK_EQ(session.statistics().errors, 0);
    CHECK_EQ(rig.engine->problems, 0);
    CHECK_EQ(rig.engine->unknown, 0);
    CHECK_EQ(rig.engine->inits, 1);
    CHECK_EQ(rig.engine->rc_inits, 2);
    CHECK_EQ(rig.engine->sessions.size(), 1);
    const F::Session& s = rig.engine->sessions.begin()->second;
    CHECK_EQ(s.width, aligned_w);
    CHECK_EQ(s.height, aligned_h);
    CHECK(rig.engine->task_packets.size() == kPictures + 1);
    CHECK(rig.engine->task_packets[0] == kBeginIds);
    // The quantiser changes: I (sent by the begin task) -> P at 1 -> I at 4 -> P at 5.
    for (uint32_t i = 0; i < kPictures; ++i) {
      const bool change = i == 1 || i == 4 || i == 5;
      CHECK(rig.engine->task_packets[i + 1] == picture_ids(change));
    }
    CHECK_EQ(session.rate_control_updates(), 3);
    CHECK_EQ(rig.engine->encoded.size(), kPictures);
    uint32_t previous = 0;
    for (uint32_t i = 0; i < kPictures; ++i) {
      const F::Encode& e = rig.engine->encoded[i];
      const bool idr = i % kInterval == 0;
      CHECK_EQ(e.standard, F::kStandardHevc);
      CHECK_EQ(e.pic_type, idr ? 2u : 1u);   // RENC_UVD_PICTURE_TYPE_I / _P
      CHECK_EQ(e.qp, idr ? session.quantiser_i() : session.quantiser_p());
      if (idr) {
        CHECK_EQ(e.reference, 0xFFFFFFFFu);
      } else {
        CHECK_EQ(e.reference, previous);
        CHECK(e.reconstructed != e.reference);
      }
      CHECK(e.reconstructed < 2);
      previous = e.reconstructed;
    }
    // The P pictures of a moving square skip most of their coding units.
    CHECK(rig.engine->encoded[1].skipped > 0);
  }
  CHECK_EQ(rig.engine->closes, 1);
  CHECK(rig.engine->sessions.empty());
  CHECK(!rig.wedged);
  // The lease came back: a new session can prepare.
  AmdVideoUvdEncEncoder again(rig.arena, rig.target(), config(W, H, 2));
  CHECK(again.prepare());
}

void test_input_formats() {
  // NV12 and BGRA input go through the same path (converted to I420, then packed).
  for (PixelFormat format : {PixelFormat::Nv12, PixelFormat::Bgra8888}) {
    Rig rig;
    EncoderConfig c = config(64, 48, 30);
    c.input = format;
    AmdVideoUvdEncEncoder session(rig.arena, rig.target(), c);
    CHECK(session.prepare());
    drivertest::DmaArena source_arena{2ull << 20};
    VideoFrameBuffer source(source_arena);
    CHECK(source.allocate({64, 48, format}));
    VideoPacket packet;
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe && packet.data.size() > 4);
    // A frame of another format is refused.
    drivertest::DmaArena other_arena{2ull << 20};
    VideoFrameBuffer other(other_arena);
    CHECK(other.allocate({64, 48, PixelFormat::I420}));
    CHECK(session.submit(other.frame(0, true)) == SubmitResult::Invalid);
    CHECK_EQ(rig.engine->problems, 0);
  }
}

void test_refusals() {
  {
    Rig rig;
    std::vector<EncoderConfig> bad;
    bad.push_back(config(64, 48, 4, VideoCodec::H264));
    bad.push_back(config(64, 48, 4, VideoCodec::Av1));
    bad.push_back(config(65, 48, 4));
    bad.push_back(config(64, 47, 4));
    bad.push_back(config(14, 48, 4));
    bad.push_back(config(64, 14, 4));
    EncoderConfig rate = config(64, 48, 4);
    rate.fps_numerator = 0;
    bad.push_back(rate);
    EncoderConfig format = config(64, 48, 4);
    format.input = PixelFormat::P010;
    bad.push_back(format);
    for (const EncoderConfig& c : bad) {
      AmdVideoUvdEncEncoder session(rig.arena, rig.target(), c);
      CHECK(!session.prepare());
    }
    AmdVideoUvdEncTarget no_ring = rig.target();
    no_ring.ring = nullptr;
    AmdVideoUvdEncEncoder a(rig.arena, no_ring, config(64, 48, 4));
    CHECK(!a.prepare());
    AmdVideoUvdEncTarget no_version = rig.target();
    no_version.interface_version = 0;
    AmdVideoUvdEncEncoder b(rig.arena, no_version, config(64, 48, 4));
    CHECK(!b.prepare());
    // Unprepared: every picture is refused.
    drivertest::DmaArena source_arena{1ull << 20};
    VideoFrameBuffer source(source_arena);
    CHECK(source.allocate({64, 48, PixelFormat::I420}));
    CHECK(b.submit(source.frame(0, true)) == SubmitResult::Invalid);
    // One session holds the memory at a time.
    AmdVideoUvdEncEncoder first(rig.arena, rig.target(), config(64, 48, 4));
    CHECK(first.prepare());
    AmdVideoUvdEncEncoder second(rig.arena, rig.target(), config(64, 48, 4));
    CHECK(!second.prepare());
    CHECK_EQ(rig.engine->jobs, 0);
  }
  {
    Rig rig(RingFlavor::VcnEncode);   // a ring of another flavor
    AmdVideoUvdEncEncoder session(rig.arena, rig.target(), config(64, 48, 4));
    CHECK(!session.prepare());
  }
  {
    Rig rig(RingFlavor::UvdEncode, 256 * 1024);   // too little work memory: the lease is given back
    AmdVideoUvdEncEncoder session(rig.arena, rig.target(), config(1920, 1080, 4));
    CHECK(!session.prepare());
    AmdVideoUvdEncEncoder small(rig.arena, rig.target(), config(16, 16, 4));
    CHECK(!small.prepare());   // 128 KiB of session buffer and two 96 KiB pictures do not fit either
    CHECK(rig.memory.try_lease());
    rig.memory.release_lease();
  }
}

void test_failures() {
  drivertest::DmaArena source_arena{1ull << 20};
  VideoFrameBuffer source(source_arena);
  CHECK(source.allocate({64, 48, PixelFormat::I420}));
  paint_encode_test_picture(source, 64, 48, 0);
  // No output, a failed status, a malformed size: that picture fails, the next one is an IDR.
  for (int mode = 0; mode < 3; ++mode) {
    Rig rig;
    AmdVideoUvdEncEncoder session(rig.arena, rig.target(), config(64, 48, 30));
    CHECK(session.prepare());
    VideoPacket packet;
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
    rig.engine->no_output = mode == 0;
    rig.engine->uvd_failed_status = mode == 1;
    rig.engine->corrupt_feedback = mode == 2;
    CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Invalid);
    CHECK(!session.receive(&packet));
    CHECK_EQ(session.statistics().errors, 1);
    rig.engine->no_output = rig.engine->uvd_failed_status = rig.engine->corrupt_feedback = false;
    CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Accepted);
    CHECK(session.receive(&packet) && packet.keyframe);
    CHECK(!session.wedged());
    CHECK_EQ(rig.engine->encoded.back().pic_type, 2);
  }
  // A stalled engine: the session is wedged, every later picture is refused, and closing sends nothing.
  {
    Rig rig;
    {
      AmdVideoUvdEncEncoder session(rig.arena, rig.target(), config(64, 48, 30));
      CHECK(session.prepare());
      VideoPacket packet;
      CHECK(session.submit(source.frame(0, true)) == SubmitResult::Accepted);
      CHECK(session.receive(&packet));
      rig.engine->stalled = true;
      CHECK(session.submit(source.frame(1000, true)) == SubmitResult::Invalid);
      CHECK(session.wedged());
      CHECK(rig.wedged);
      rig.engine->stalled = false;
      CHECK(session.submit(source.frame(2000, true)) == SubmitResult::Invalid);
    }
    CHECK_EQ(rig.engine->closes, 0);
  }
  // The begin task itself stalls.
  {
    Rig rig;
    rig.engine->stalled = true;
    AmdVideoUvdEncEncoder session(rig.arena, rig.target(), config(64, 48, 30));
    CHECK(session.prepare());
    CHECK(session.submit(source.frame(0, true)) == SubmitResult::Invalid);
    CHECK(session.wedged() && !session.session_open());
  }
}

// --- the engine

void test_engine() {
  const uint32_t ok_fw = uvd_stored(1, 130, 16), old_fw = uvd_stored(1, 130, 15);
  for (Chip chip : {Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM, Chip::Vega10, Chip::Vega12, Chip::Vega20}) {
    Rig rig;
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    CHECK(!engine.configured());
    CHECK(engine.enable(rig.engine_config(chip, ok_fw)) == EncodeEnable::Enabled);
    CHECK(engine.ready() && engine.running() && engine.configured());
    CHECK(strcmp(engine.status(), "H.265 encode on the engine (self-test passed)") == 0);
    CHECK_EQ(rig.engine->encoded.size(), AmdVideoUvdEncEngine::kSelfTestPictures);
    CHECK_EQ(rig.engine->closes, 1);
    CHECK_EQ(rig.engine->problems, 0);
    {
      UniquePointer<IVideoEncoder> session = engine.create_encoder(config(320, 240, 30));
      CHECK(session.get() != nullptr);
      CHECK_EQ(engine.open_sessions(), 1);
      CHECK(session->codec() == VideoCodec::Hevc);
      // The memory is held: a second session is refused.
      CHECK(engine.create_encoder(config(64, 48, 30)).get() == nullptr);
    }
    CHECK_EQ(engine.open_sessions(), 0);
    CHECK(engine.create_encoder(config(64, 48, 30, VideoCodec::H264)).get() == nullptr);
    CHECK(engine.create_encoder(config(1920, 1080, 30)).get() != nullptr);   // 1.3: up to 4096 x 4096
    CHECK(engine.create_encoder(config(4098, 2160, 30)).get() == nullptr);
    CHECK(engine.create_encoder(config(1920, 4098, 30)).get() == nullptr);
    engine.disable();
    CHECK(!engine.ready());
    CHECK(strcmp(engine.status(), "UVD-ENC engine given up") == 0);
    CHECK(engine.create_encoder(config(64, 48, 30)).get() == nullptr);
  }
  // Polaris below firmware 1.130.16, and chips without UVD-ENC.
  for (Chip chip : {Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    Rig rig;
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    CHECK(engine.enable(rig.engine_config(chip, old_fw)) == EncodeEnable::NoEncode);
    CHECK(!engine.ready());
    CHECK_EQ(rig.engine->jobs, 0);
  }
  for (Chip chip : {Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::Hawaii, Chip::Raven, Chip::Navi10}) {
    Rig rig;
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    CHECK(engine.enable(rig.engine_config(chip, ok_fw)) == EncodeEnable::NoEncode);
  }
  {
    Rig rig;
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    AmdVideoUvdEncConfig c = rig.engine_config(Chip::Count, ok_fw);
    CHECK(engine.enable(c) == EncodeEnable::BadConfig);
    c = rig.engine_config(Chip::Vega10, ok_fw);
    c.ring = nullptr;
    CHECK(engine.enable(c) == EncodeEnable::BadConfig);
    c = rig.engine_config(Chip::Vega10, ok_fw);
    c.mapper = nullptr;
    CHECK(engine.enable(c) == EncodeEnable::BadConfig);
    CHECK(strcmp(engine.status(), "no work memory for encoding") == 0);
    CHECK_EQ(rig.engine->jobs, 0);
  }
  {
    Rig rig(RingFlavor::VcnEncode);
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    CHECK(engine.enable(rig.engine_config(Chip::Vega10, ok_fw)) == EncodeEnable::BadConfig);
  }
  // The self-test: the engine stalls, or its pictures are wrong.
  {
    Rig rig;
    rig.engine->stalled = true;
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    CHECK(engine.enable(rig.engine_config(Chip::Vega10, ok_fw)) == EncodeEnable::EngineFailed);
    CHECK(!engine.ready() && !engine.running());
    CHECK(engine.create_encoder(config(64, 48, 30)).get() == nullptr);
    // Enabled again after the family unit reset the engine.
    rig.engine->stalled = false;
    rig.mmio.poke(kRptr.dword * 4, 0);
    Rig fresh;
    AmdVideoUvdEncEngine again(fresh.arena, fresh.time);
    CHECK(again.enable(fresh.engine_config(Chip::Vega10, ok_fw)) == EncodeEnable::Enabled);
  }
  {
    Rig rig;
    rig.engine->uvd_failed_status = true;
    AmdVideoUvdEncEngine engine(rig.arena, rig.time);
    CHECK(engine.enable(rig.engine_config(Chip::Polaris10, ok_fw)) == EncodeEnable::TestFailed);
    CHECK(strcmp(engine.status(), "the H.265 encode self-test failed; H.265 is not encoded on the engine") == 0);
    CHECK(engine.create_encoder(config(64, 48, 30)).get() == nullptr);
  }
}

// --- the device

void test_device() {
  const uint32_t ok_fw = uvd_stored(1, 130, 16);
  Rig rig;
  AmdVideoUvdCodecDevice device(rig.arena, rig.time);
  CHECK((device.info().accelerated_encode_codecs & codec_mask(VideoCodec::Hevc)) == 0);
  CHECK(strstr(device.engine_summary(), "UVD-ENC") == nullptr);
  CHECK(device.enable_uvd_encode(rig.engine_config(Chip::Polaris10, ok_fw)) == EncodeEnable::Enabled);
  CHECK_EQ(device.info().accelerated_encode_codecs, codec_mask(VideoCodec::Hevc));
  CHECK(strstr(device.engine_summary(), "UVD-ENC: H.265 encode on the engine") != nullptr);
  CHECK(device.uvd_encode_engine().ready());
  const size_t before = rig.engine->encoded.size();
  {
    UniquePointer<IVideoEncoder> session = device.create_encoder(config(64, 48, 30));
    CHECK(session.get() != nullptr);
    CHECK_EQ(device.uvd_encode_engine().open_sessions(), 1);
    drivertest::DmaArena source_arena{1ull << 20};
    VideoFrameBuffer source(source_arena);
    CHECK(source.allocate({64, 48, PixelFormat::I420}));
    VideoPacket packet;
    CHECK(session->submit(source.frame(0, true)) == SubmitResult::Accepted);
    CHECK(session->receive(&packet) && packet.keyframe);
    CHECK_EQ(rig.engine->encoded.size(), before + 1);
    // A second H.265 session while the first holds the engine: the CPU has no H.265 encoder (SoftwareVideoCodec), so none.
    UniquePointer<IVideoEncoder> cpu = device.create_encoder(config(64, 48, 30));
    CHECK(cpu.get() == nullptr);
    CHECK_EQ(device.uvd_encode_engine().open_sessions(), 1);
  }
  CHECK_EQ(device.uvd_encode_engine().open_sessions(), 0);
  // H.264 is not UVD-ENC's: the CPU (no VCE engine here).
  {
    const uint32_t jobs = rig.engine->jobs;
    UniquePointer<IVideoEncoder> h264 = device.create_encoder(config(64, 48, 30, VideoCodec::H264));
    CHECK(h264.get() != nullptr);
    CHECK_EQ(rig.engine->jobs, jobs);
  }
  device.disable_uvd_encode();
  CHECK_EQ(device.info().accelerated_encode_codecs, 0);
  CHECK(strstr(device.engine_summary(), "UVD-ENC: UVD-ENC engine given up") != nullptr);
  {
    const uint32_t jobs = rig.engine->jobs;
    UniquePointer<IVideoEncoder> session = device.create_encoder(config(64, 48, 30));
    CHECK(session.get() == nullptr);   // not on the engine, and the CPU has no H.265 encoder
    CHECK_EQ(rig.engine->jobs, jobs);
  }
  // A Polaris with old firmware: nothing on the engine, the summary says why.
  CHECK(device.enable_uvd_encode(rig.engine_config(Chip::Polaris11, uvd_stored(1, 100, 0))) == EncodeEnable::NoEncode);
  CHECK_EQ(device.info().accelerated_encode_codecs, 0);
  CHECK(strstr(device.engine_summary(), "1.130.16") != nullptr);
  device.shutdown();
  CHECK(!device.uvd_encode_engine().ready());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_slice_header();
  test_session(64, 48, 64, 48);
  test_session(72, 40, 128, 48);
  test_session(320, 240, 320, 240);
  test_input_formats();
  test_refusals();
  test_failures();
  test_engine();
  test_device();
  if (g_failed != 0) {
    printf("AmdVideoUvdEncTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoUvdEncTest: all passed\n");
  return 0;
}
