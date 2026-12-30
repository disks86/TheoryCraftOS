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

// Host test of the Navi 4x upper video interface (AmdNavi4xVideoCodec, checklist H6b) on the video block's register model
// (FakeAmdNavi4xVcn.hpp): AmdNavi4xVideo brought up on VCN 5.0.0, with the unified ring of instance 0 run by FakeAmdVideoDecodeEngine
// (the VCN 4+ unified package with its signature) and a stand-in firmware that writes the CPU decoder's pictures into the decode target,
// as the firmware would; the work memory is a host arena behind a fake mapper at an MC address in video memory.
//
//   - video_up after start: work memory for decode and encode, H.264 decoding on the engine (the capability table with the instance's
//     codec-disable fuse), the other codecs and encoding (the stand-in does not encode) on the CPU, a session through the engine whose
//     pictures equal the CPU decoder's;
//   - suspend, stop and a VCN reset end every engine-backed session first, give back the memory, and the sessions go on (on the CPU while
//     video is down, on the engine again after resume); a session made while video is down stays on the CPU;
//   - refusals: no work memory, no instance running, a hung engine during the self-test;
//   - a session that outlives the interface, sessions on two threads while video goes down and up.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVcn.hpp"
#include "FakeAmdVideoRingDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideoCodec.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnSelfTest.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

using namespace hardware;
using namespace hardware::amd_navi4x;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVcnInstance;
using drivertest::FakeNavi4xVideoDoorbells;
using drivertest::FakeNavi4xVideoHost;
using drivertest::FakeVcn50Regs;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kUcodeBytes = 4096, kUcodeOffset = 256, kUcodeVersion = 0x09118011;

std::vector<uint8_t> vcn_file() {
  std::vector<uint8_t> f(kUcodeOffset + kUcodeBytes, 0);
  auto put32 = [&](size_t at, uint32_t v) { memcpy(&f[at], &v, 4); };
  auto put16 = [&](size_t at, uint16_t v) { memcpy(&f[at], &v, 2); };
  put32(0, static_cast<uint32_t>(f.size()));
  put32(4, 32);
  put16(8, 1);
  put16(10, 0);
  put16(12, 5);
  put16(14, 0);
  put32(16, kUcodeVersion);
  put32(20, kUcodeBytes);
  put32(24, kUcodeOffset);
  for (uint32_t i = 0; i < kUcodeBytes; ++i) f[kUcodeOffset + i] = static_cast<uint8_t>(i * 7 + 3);
  return f;
}

VideoInputs inputs_one() {
  VideoInputs in;
  in.vcn = amd_video::IpVersion{5, 0, 0};
  in.instance[0].present = true;
  in.instance[0].bases[0] = drivertest::kFakeVcnBase0[0];
  in.instance[0].bases[1] = drivertest::kFakeVcnBase0[1];
  in.instance[0].base_count = 2;
  in.instance[0].codec_disable = amd_video::kCodecDisableVp9;
  in.gb_addr_config = 0x00000545;
  in.agp_identity = true;
  in.agp_end = MemoryPlan::kAgpIdentityEnd;
  return in;
}

uint32_t word(const uint8_t* p, uint64_t offset) {
  uint32_t v;
  memcpy(&v, p + offset, 4);
  return v;
}

// The CPU decoder's pictures of the self-test stream by decode order (pts k x 1000), as I420.
struct Reference {
  std::map<int64_t, std::vector<uint8_t>> i420;
  std::map<int64_t, VideoFormat> format;
};

std::vector<uint8_t> bytes_of(const VideoFrame& f) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p)
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + f.format.plane_width(p));
  return bytes;
}

struct Stream {
  DmaArena heap{4ull << 20};
  AmdVcnSelfTest::Stream stream{heap};
  Reference ref;
  Stream() {
    CHECK(AmdVcnSelfTest::build_stream(heap, &stream) && stream.count == AmdVcnSelfTest::kPictures);
    H264Decoder dec(heap);
    auto take = [&] {
      VideoFrame f;
      while (dec.receive(&f)) {
        ref.i420[f.pts_us] = bytes_of(f);
        ref.format[f.pts_us] = f.format;
      }
    };
    for (uint32_t i = 0; i < stream.count; ++i) {
      take();
      dec.decode(stream.packet(i), int64_t{i} * 1000);
      take();
    }
    dec.flush();
    take();
    CHECK(ref.i420.size() == AmdVcnSelfTest::kPictures);
  }
  VideoPacket packet(uint32_t i) const {
    VideoPacket p;
    p.data = stream.packet(i);
    p.pts_us = int64_t{i} * 1000;
    return p;
  }
};

const Stream& the_stream() {
  static Stream s;
  return s;
}

// The CPU's way into the work memory: physical [kPhysicalBase, + size) is the host arena.
struct FakeMapper final : IRegisterMapper {
  uint8_t* host = nullptr;
  uint64_t physical_base = 0, size = 0;
  std::atomic<uint32_t> maps{0};
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (physical < physical_base || length > size || physical - physical_base > size - length) return false;
    ++maps;
    *region = MmioRegion(reinterpret_cast<uint64_t>(host + (physical - physical_base)), length);
    return true;
  }
};

// The engines' side of IAmdNavi4xVideoWork: CPU-visible video memory handed out first-fit from the start of the arena.
struct FakeWork final : IAmdNavi4xVideoWork {
  static constexpr uint64_t kGpuBase = 0x80'0000'0000ull + (32ull << 20), kPhysicalBase = 0xE000'0000ull;
  static constexpr uint64_t kBytes = AmdNavi4xVideoCodec::kDecodeWorkBytes + AmdNavi4xVideoCodec::kEncodeWorkBytes;
  std::vector<uint8_t> arena = std::vector<uint8_t>(kBytes);
  FakeMapper mapper;
  bool refuse = false, refuse_encode = false, no_mapper = false;
  uint64_t next = 0;
  int live = 0, allocations = 0, releases = 0;
  FakeWork() {
    mapper.host = arena.data();
    mapper.physical_base = kPhysicalBase;
    mapper.size = arena.size();
  }
  bool allocate_video_work(uint64_t bytes, VideoWorkMemory* out) override {
    *out = VideoWorkMemory();
    ++allocations;
    if (refuse || (refuse_encode && live == 1) || bytes % kVideoWorkAlignment != 0 || bytes > kBytes - next) return false;
    out->mapper = no_mapper ? nullptr : &mapper;
    out->gpu = kGpuBase + next;
    out->physical = kPhysicalBase + next;
    out->bytes = bytes;
    out->vram_offset = (32ull << 20) + next;
    next += bytes;
    ++live;
    return true;
  }
  void release_video_work(VideoWorkMemory& memory) override {
    if (!memory.valid()) return;
    ++releases;
    --live;
    if (live == 0) next = 0;
    memory = VideoWorkMemory();
  }
  uint8_t* translate(uint64_t gpu, uint64_t bytes) {
    if (gpu < kGpuBase || bytes > arena.size() || gpu - kGpuBase > arena.size() - bytes) return nullptr;
    return arena.data() + (gpu - kGpuBase);
  }
};

struct Rig {
  FakeNavi4xGpu gpu;
  DmaArena arena{256ull << 20};
  FakeNavi4xVcnInstance vcn0{gpu.regs, drivertest::kFakeVcnBase0[1]};
  FakeNavi4xVideoHost host{arena};
  FakeNavi4xVideoDoorbells doorbells{gpu.regs};
  AmdNavi4xVideo video{gpu.mmio, doorbells.bar, arena, host};
  std::vector<uint8_t> file = vcn_file();
  FakeWork work;
  std::unique_ptr<drivertest::FakeAmdVideoRingDevice> front;
  const amd_video::AmdVideoRing* front_ring = nullptr;
  std::mutex engine_lock;
  bool stall_when_running = false;   // the engine stops answering once the bring-up is over (the self-tests hang)
  bool write_pictures = true;
  std::map<uint32_t, uint64_t> buffer;
  int creates = 0, destroys = 0, decodes = 0, session_decodes = 0, problems = 0;

  Rig() {
    doorbells.install(video);
    // Instance 0's unified doorbell: the ring front end of FakeAmdVideoRingDevice (fences, END, the register packets), and behind it the
    // firmware's reading of each decode IB (run_ib). The bring-up's ring and IB tests run on it too.
    doorbells.bar.define(uint64_t{AmdNavi4xVideo::unified_doorbell(0)} * 4).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> hold(engine_lock);
      gpu.regs.poke((uint64_t{drivertest::kFakeVcnBase0[1]} + FakeVcn50Regs::kRbWptr) * 4, v & 0xFFFFFFFFu);
      amd_video::AmdVideoRing* ring = video.unified_ring(0);
      if (ring == nullptr) return;
      if (!front || front_ring != ring) {
        front = std::make_unique<drivertest::FakeAmdVideoRingDevice>(
            gpu.regs, amd_video::reg::Reg{drivertest::kFakeVcnBase0[1] + FakeVcn50Regs::kRbRptr, 0, false}, *ring);
        front_ring = ring;
      }
      front->stalled = stall_when_running && video.running();
      const uint32_t ibs = front->ibs;
      front->kick(static_cast<uint32_t>(v));
      if (front->ibs == ibs + 1) run_ib(front->last_ib);
      else if (front->ibs != ibs) ++problems;   // one IB per submission
    });
    CHECK(video.set_firmware(ConstByteView(file.data(), file.size())) == VideoStep::kNone);
  }

  // The unified package of VideoCodecs.md 10.7 (signature, engine info "decode", rvcn_decode_buffer_t with its 16 address slots in
  // structure order and the command of each, VideoCodecs.DecodeMessages.md); an encode IB (the encode self-test) is not read.
  static constexpr uint32_t kSlotCommand[16] = {0x0, 0x1, 0x2, 0x5, 0x100, 0x206, 0x3, 0xFFFF, 0x4, 0xFFFF, 0x204, 0xFFFF, 0x700, 0xFFFF,
                                                0xFFFF, 0xFFFF};
  void run_ib(uint64_t address) {
    // The sessions' IBs are in the work memory (MC addresses); the bring-up's IB test is in DMA memory.
    const uint8_t* ib = work.translate(address, 64 * 4);
    if (ib == nullptr) ib = static_cast<const uint8_t*>(hardware::driver::dma_pointer(address));
    if (ib == nullptr) {
      ++problems;
      return;
    }
    size_t i = word(ib, 4) == 0x30000002u ? 4 : 0;
    if (word(ib, 4 * (i + 1)) != 0x30000001u || word(ib, 4 * (i + 2)) != 3) return;
    i += 4;
    if (word(ib, 4 * i) != 140 || word(ib, 4 * (i + 1)) != 1) {
      ++problems;
      return;
    }
    i += 2;
    for (uint32_t slot = 0; slot < 16; ++slot) {
      const uint64_t a = (uint64_t{word(ib, 4 * (i + 1 + 2 * slot))} << 32) | word(ib, 4 * (i + 2 + 2 * slot));
      if (a != 0 && kSlotCommand[slot] != 0xFFFF) on_buffer(kSlotCommand[slot], a);
    }
    on_start();
  }

  void on_buffer(uint32_t command, uint64_t address) {
    buffer[command] = address;
    if (command != 0) return;
    const uint8_t* m = work.translate(address, 40);
    if (m == nullptr) return;   // the bring-up's IB test: its messages are in DMA memory, not in the work memory
    const uint32_t type = word(m, 12);
    if (type == 0) {
      ++creates;
      session_decodes = 0;
    }
    if (type == 2) ++destroys;
  }
  // The stand-in firmware (the decode message of rvcn_dec_message_decode_t: H.264 = 7, target size, pitch and chroma offset).
  void on_start() {
    const uint8_t* m = work.translate(buffer[0], 1360);
    if (m == nullptr || word(m, 12) != 1) return;
    const uint32_t dec = 56;
    const uint32_t k = static_cast<uint32_t>(session_decodes++);
    ++decodes;
    if (!write_pictures || word(m, dec) != 7) return;
    const Reference& reference = the_stream().ref;
    const auto frame = reference.i420.find(int64_t{k} * 1000);
    const uint32_t dt_size = word(m, dec + 24), pitch = word(m, dec + 100), chroma_offset = word(m, dec + 144);
    uint8_t* target = work.translate(buffer[2], dt_size);
    if (frame == reference.i420.end() || target == nullptr) {
      ++problems;
      return;
    }
    const VideoFormat& fmt = reference.format.at(int64_t{k} * 1000);
    const std::vector<uint8_t>& yuv = frame->second;
    const uint32_t cw = fmt.chroma_width(), ch = fmt.chroma_height();
    if (uint64_t{pitch} * fmt.height > dt_size || chroma_offset + uint64_t{pitch} * ch > dt_size) {
      ++problems;
      return;
    }
    for (uint32_t y = 0; y < fmt.height; ++y) memcpy(target + uint64_t{pitch} * y, yuv.data() + uint64_t{y} * fmt.width, fmt.width);
    const uint8_t* u = yuv.data() + uint64_t{fmt.width} * fmt.height;
    const uint8_t* v = u + uint64_t{cw} * ch;
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        target[chroma_offset + uint64_t{pitch} * y + 2 * x] = u[uint64_t{y} * cw + x];
        target[chroma_offset + uint64_t{pitch} * y + 2 * x + 1] = v[uint64_t{y} * cw + x];
      }
  }
};

// The interface told of the video block for as long as it lives (the block's destructor stops it, which calls the client).
struct Attached {
  Rig& rig;
  Attached(Rig& r, AmdNavi4xVideoCodec& codec) : rig(r) { rig.video.set_client(&codec, &rig.work); }
  ~Attached() { rig.video.set_client(nullptr, nullptr); }
};

DecoderConfig h264() {
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  return c;
}

// Decodes packets [from, to) of the self-test stream (then flush when `flush`) and returns the pictures.
std::vector<std::vector<uint8_t>> decode(IVideoDecoder& d, uint32_t from, uint32_t to, bool flush) {
  std::vector<std::vector<uint8_t>> out;
  auto drain = [&] {
    VideoFrame f;
    while (d.receive(&f)) out.push_back(bytes_of(f));
  };
  for (uint32_t i = from; i < to; ++i) {
    CHECK(d.submit(the_stream().packet(i)) == SubmitResult::Accepted);
    drain();
  }
  if (flush) {
    d.flush();
    drain();
  }
  return out;
}

std::vector<std::vector<uint8_t>> reference_pictures() {
  std::vector<std::vector<uint8_t>> out;
  for (const auto& [pts, bytes] : the_stream().ref.i420) out.push_back(bytes);
  return out;
}

// --- tests --------------------------------------------------------------------------------------------------------------------------------------

void test_up_and_decode() {
  Rig rig;
  AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{true, PciAddress{0, 3, 0}, 16ull << 30});
  CHECK(codec.state() == VideoCodecState::kDown);
  CHECK(codec.info().hardware_engine && codec.info().accelerated_decode_codecs == 0);
  CHECK(codec.can_decode(VideoCodec::H264) && codec.can_encode(VideoCodec::H264));   // the CPU serves everything before video is up
  PciAddress where;
  CHECK(codec.gpu_location(&where) && where.device == 3 && codec.gpu_memory_bytes() == (16ull << 30));
  CHECK(codec.codec_device() == &codec);
  // A session made before video is up runs on the CPU and stays there.
  UniquePointer<IVideoDecoder> early = codec.create_decoder(h264());
  CHECK(static_cast<bool>(early));

  Attached attached(rig, codec);
  VideoReport r;
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
  CHECK(codec.state() == VideoCodecState::kUp && codec.instance() == 0);
  CHECK(codec.decode_result() == amd_video::DecodeEnable::Enabled);
  CHECK(codec.encode_result() != amd_video::EncodeEnable::Enabled);   // the stand-in does not encode: the test fails, the CPU encodes
  CHECK(rig.work.live == 2 && rig.work.mapper.maps > 0);
  CHECK(codec.info().accelerated_decode_codecs == codec_mask(VideoCodec::H264));
  CHECK((codec.device().engine_decode_codecs() & codec_mask(VideoCodec::Vp9)) == 0);   // the instance's codec-disable fuse
  CHECK(strstr(codec.engine_summary(), "H.264") != nullptr);
  CHECK(rig.problems == 0);

  const int creates = rig.creates, decodes = rig.decodes;
  UniquePointer<IVideoDecoder> session = codec.create_decoder(h264());
  CHECK(static_cast<bool>(session) && session->codec() == VideoCodec::H264);
  CHECK(codec.sessions() == 2);
  // A second H.264 session while the first holds the engine: straight to the CPU (the device is not asked, so its refused engine
  // session never resets the first one's work memory).
  UniquePointer<IVideoDecoder> second = codec.create_decoder(h264());
  CHECK(static_cast<bool>(second) && codec.sessions() == 3);
  const auto pictures = decode(*session, 0, the_stream().stream.count, true);
  CHECK(pictures == reference_pictures());
  CHECK(decode(*second, 0, the_stream().stream.count, true) == reference_pictures());
  CHECK(rig.creates == creates + 1 && rig.decodes == decodes + int(AmdVcnSelfTest::kPictures));
  second.reset();
  CHECK(session->statistics().packets == AmdVcnSelfTest::kPictures);
  // The early session decodes on the CPU (nothing of it reaches the engine).
  const int before = rig.decodes;
  CHECK(decode(*early, 0, the_stream().stream.count, true) == reference_pictures());
  CHECK(rig.decodes == before);
  // VP9 is fused off on this instance; an encoder runs on the CPU.
  DecoderConfig vp9;
  vp9.codec = VideoCodec::Vp9;
  CHECK(static_cast<bool>(codec.create_decoder(vp9)));
  EncoderConfig ec;
  ec.codec = VideoCodec::H264;
  ec.width = 64;
  ec.height = 48;
  ec.input = PixelFormat::I420;
  UniquePointer<IVideoEncoder> encoder = codec.create_encoder(ec);
  CHECK(static_cast<bool>(encoder) && encoder->codec() == VideoCodec::H264);
  session.reset();
  early.reset();
  encoder.reset();
  CHECK(codec.sessions() == 0);
  rig.video.stop();
  CHECK(codec.state() == VideoCodecState::kDown && rig.work.live == 0 && codec.ended_sessions() == 0);
  CHECK(codec.info().accelerated_decode_codecs == 0);
  rig.video.release();
  for (VideoCodecState s : {VideoCodecState::kDown, VideoCodecState::kNoInstance, VideoCodecState::kNoMemory, VideoCodecState::kUp})
    CHECK(strcmp(video_codec_state_name(s), "unknown") != 0);
}

void test_suspend_resume() {
  Rig rig;
  AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
  CHECK(!codec.gpu_location(nullptr));
  Attached attached(rig, codec);
  CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
  UniquePointer<IVideoDecoder> session = codec.create_decoder(h264());
  const int creates = rig.creates;
  // Two pictures on the engine, then the sleep: the session is ended (its destroy message went to the engine) and the memory given back.
  decode(*session, 0, 2, false);
  CHECK(rig.creates == creates + 1);
  const int destroys = rig.destroys;
  rig.video.suspend();
  CHECK(codec.state() == VideoCodecState::kDown && codec.ended_sessions() == 1 && rig.work.live == 0);
  CHECK(rig.destroys == destroys + 1);
  CHECK(session->statistics().packets == 2);   // kept across the end of the real session
  VideoFrame none;
  CHECK(!session->receive(&none) && session->output_format().width == 0);
  // While video is down the session goes on, on the CPU (from the next keyframe: the stream again).
  const int engine_decodes = rig.decodes;
  session->reset();
  CHECK(decode(*session, 0, the_stream().stream.count, true) == reference_pictures());
  CHECK(rig.decodes == engine_decodes);
  CHECK(session->statistics().packets == 2 + AmdVcnSelfTest::kPictures);
  // Resume: the engine path again (its self-tests run again); the session made on the CPU stays there, a new one goes to the engine.
  CHECK(rig.video.resume() == VideoStep::kNone);
  CHECK(codec.state() == VideoCodecState::kUp && codec.decode_result() == amd_video::DecodeEnable::Enabled && rig.work.live == 2);
  const int c2 = rig.creates;
  CHECK(decode(*session, 0, the_stream().stream.count, true) == reference_pictures());
  CHECK(rig.creates == c2);
  UniquePointer<IVideoDecoder> fresh = codec.create_decoder(h264());
  CHECK(decode(*fresh, 0, the_stream().stream.count, true) == reference_pictures());
  CHECK(rig.creates == c2 + 1);
  // video_down twice in a row does nothing more.
  codec.video_down();
  codec.video_down();
  CHECK(codec.ended_sessions() == 2 && rig.work.live == 0);
  codec.shutdown();
  rig.video.stop();
  rig.video.release();
}

void test_reset() {
  Rig rig;
  AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
  Attached attached(rig, codec);
  CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
  UniquePointer<IVideoDecoder> session = codec.create_decoder(h264());
  decode(*session, 0, 1, false);
  // A VCN reset of the instance the interface uses: down before, up after (the self-tests on the recovered ring).
  CHECK(rig.video.reset_vcn(0, rig.gpu.time.now_us()) == VideoStep::kNone);
  CHECK(codec.ended_sessions() == 1 && codec.state() == VideoCodecState::kUp);
  CHECK(codec.decode_result() == amd_video::DecodeEnable::Enabled && rig.work.live == 2);
  // The session reopens on the engine at its next packet.
  const int creates = rig.creates;
  session->reset();
  CHECK(decode(*session, 0, the_stream().stream.count, true) == reference_pictures());
  CHECK(rig.creates == creates + 1);
  session.reset();
  rig.video.stop();
  rig.video.release();
}

void test_refusals() {
  {
    // No work memory: every session on the CPU.
    Rig rig;
    rig.work.refuse = true;
    AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
    Attached attached(rig, codec);
    CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
    CHECK(codec.state() == VideoCodecState::kNoMemory && rig.work.live == 0);
    CHECK(codec.info().accelerated_decode_codecs == 0);
    UniquePointer<IVideoDecoder> s = codec.create_decoder(h264());
    const int decodes = rig.decodes;
    CHECK(decode(*s, 0, the_stream().stream.count, true) == reference_pictures() && rig.decodes == decodes);
    s.reset();
    rig.video.stop();
    CHECK(codec.state() == VideoCodecState::kDown);
    rig.video.release();
  }
  {
    // Decode memory but none for encoding: decode on the engine, encoding NoMemory.
    Rig rig;
    rig.work.refuse_encode = true;
    AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
    Attached attached(rig, codec);
    CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
    CHECK(codec.decode_result() == amd_video::DecodeEnable::Enabled && codec.encode_result() == amd_video::EncodeEnable::NoMemory);
    CHECK(rig.work.live == 1);
    rig.video.stop();
    CHECK(rig.work.live == 0);
    rig.video.release();
  }
  {
    // Memory without a mapper: the device refuses the configuration (BadConfig) and the memory goes back at the next down.
    Rig rig;
    rig.work.no_mapper = true;
    AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
    Attached attached(rig, codec);
    CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
    CHECK(codec.state() == VideoCodecState::kUp && codec.decode_result() == amd_video::DecodeEnable::BadConfig);
    CHECK(codec.info().accelerated_decode_codecs == 0);
    rig.video.stop();
    CHECK(rig.work.live == 0);
    rig.video.release();
  }
  {
    // A hung engine during the H.264 self-test: everything stays on the CPU; the ring is wedged until the next up.
    Rig rig;
    rig.stall_when_running = true;
    AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
    Attached attached(rig, codec);
    CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
    CHECK(codec.decode_result() == amd_video::DecodeEnable::EngineFailed);
    CHECK(codec.info().accelerated_decode_codecs == 0);
    UniquePointer<IVideoDecoder> s = codec.create_decoder(h264());
    CHECK(decode(*s, 0, the_stream().stream.count, true) == reference_pictures());
    s.reset();
    rig.video.stop();
    CHECK(rig.work.live == 0);
    rig.video.release();
  }
  {
    // A client up without a started instance (called directly): nothing set up.
    Rig rig;
    AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
    codec.video_up(rig.video, rig.work);
    CHECK(codec.state() == VideoCodecState::kNoInstance && rig.work.allocations == 0);
    codec.video_down();
    CHECK(codec.state() == VideoCodecState::kDown);
  }
  {
    // A failed bring-up never calls video_up.
    Rig rig;
    rig.host.no_memory = true;
    AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
    Attached attached(rig, codec);
    CHECK(rig.video.start(inputs_one()) != VideoStep::kNone);
    CHECK(codec.state() == VideoCodecState::kDown && rig.work.allocations == 0);
  }
}

void test_outlives() {
  Rig rig;
  auto codec = std::make_unique<AmdNavi4xVideoCodec>(rig.arena, rig.gpu.time, VideoCodecFacts{});
  rig.video.set_client(codec.get(), &rig.work);
  CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
  UniquePointer<IVideoDecoder> engine_session = codec->create_decoder(h264());
  decode(*engine_session, 0, 2, false);
  const int destroys = rig.destroys;
  // The interface goes first (the client unset in the video block): its engine session ends, the memory goes back.
  rig.video.set_client(nullptr, nullptr);
  codec.reset();
  CHECK(rig.destroys == destroys + 1 && rig.work.live == 0);
  // The session object stays usable, on the CPU device it keeps alive.
  engine_session->reset();
  CHECK(decode(*engine_session, 0, the_stream().stream.count, true) == reference_pictures());
  engine_session.reset();
  rig.video.stop();
  rig.video.release();
}

void test_threads() {
  Rig rig;
  AmdNavi4xVideoCodec codec(rig.arena, rig.gpu.time, VideoCodecFacts{});
  Attached attached(rig, codec);
  CHECK(rig.video.start(inputs_one()) == VideoStep::kNone);
  std::atomic<bool> done{false};
  std::atomic<int> bad{0}, rounds{0};
  const std::vector<std::vector<uint8_t>> want = reference_pictures();
  auto worker = [&] {
    while (!done.load()) {
      UniquePointer<IVideoDecoder> s = codec.create_decoder(h264());
      if (!s) {
        ++bad;
        continue;
      }
      // Every picture that comes out is one of the stream's (a session ended in the middle loses the pictures in flight).
      VideoFrame f;
      for (uint32_t i = 0; i < the_stream().stream.count; ++i) {
        (void)s->submit(the_stream().packet(i));
        while (s->receive(&f)) {
          const std::vector<uint8_t> b = bytes_of(f);
          bool found = false;
          for (const auto& w : want) found |= w == b;
          bad += !found;
        }
      }
      s->flush();
      while (s->receive(&f)) {
        const std::vector<uint8_t> b = bytes_of(f);
        bool found = false;
        for (const auto& w : want) found |= w == b;
        bad += !found;
      }
      ++rounds;
    }
  };
  std::thread a(worker), b(worker);
  for (int cycle = 0; cycle < 3; ++cycle) {
    while (rounds.load() < 2 * (cycle + 1)) std::this_thread::yield();
    rig.video.suspend();
    CHECK(codec.state() == VideoCodecState::kDown);
    std::this_thread::yield();
    CHECK(rig.video.resume() == VideoStep::kNone);
  }
  done = true;
  a.join();
  b.join();
  CHECK(bad.load() == 0);
  CHECK(codec.sessions() == 0);
  rig.video.stop();
  CHECK(rig.work.live == 0);
  rig.video.release();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  (void)the_stream();
  test_up_and_decode();
  test_suspend_resume();
  test_reset();
  test_refusals();
  test_outlives();
  test_threads();
  if (g_failed) {
    printf("AmdNavi4xVideoCodecTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xVideoCodecTest: all passed\n");
  return 0;
}
