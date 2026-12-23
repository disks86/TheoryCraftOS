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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdDevice.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6HevcDecoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6Mpeg2Decoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6Mpeg4Decoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdUvd6Vc1Decoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnSelfTest.hpp"

namespace hardware::amd_video {

namespace {

// The capability-table entry of a codec a session here can run (1.3).
CapsCodec caps_codec(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::H264: return CapsCodec::Avc;
    case VideoCodec::Hevc: return CapsCodec::Hevc;
    case VideoCodec::Mpeg2: return CapsCodec::Mpeg2;
    case VideoCodec::Vc1: return CapsCodec::Vc1;
    default: return CapsCodec::Mpeg4;
  }
}

const char* codec_label(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::H264: return "H.264";
    case VideoCodec::Hevc: return "H.265";
    case VideoCodec::Mpeg2: return "MPEG-2";
    case VideoCodec::Vc1: return "VC-1";
    default: return "MPEG-4";
  }
}

bool ring_wedged(const void* ring) { return static_cast<const AmdUvd6Ring*>(ring)->wedged(); }
template <class T>
uint64_t decoded_by(const void* decoder) {
  return static_cast<const T*>(decoder)->pictures_decoded();
}
H265Decoder::HashStatistics hevc_hashes(const void* decoder) { return static_cast<const AmdUvd6HevcDecoder*>(decoder)->hash_statistics(); }

// The sessions of the VC-1 tests, handed out one at a time and dropped before the test returns; `interlace` lets them take interlaced
// sequences.
class Vc1Host final : public AmdVcnSelfTest::Vc1SessionHost {
 public:
  Vc1Host(allocators::IAllocator& allocator, const AmdUvd6AvcDecoder::Engine& engine, bool interlace)
      : allocator_(allocator), engine_(engine), interlace_(interlace) {}
  bool open(const DecoderConfig& config) override {
    session_ = UniquePointer<AmdUvd6Vc1Decoder>::make(allocator_, allocator_, engine_, config);
    if (!session_) [[unlikely]] return false;
    session_->allow_interlace(interlace_);
    return session_->prepare();
  }
  IVideoDecoder& session() override { return *session_; }
  bool wedged() const override { return engine_.ring->wedged(); }
  uint64_t decoded() const override { return session_ ? session_->pictures_decoded() : 0; }
  void close() override { session_.reset(); }

 private:
  allocators::IAllocator& allocator_;
  AmdUvd6AvcDecoder::Engine engine_;
  bool interlace_;
  UniquePointer<AmdUvd6Vc1Decoder> session_;
};

template <class T>
UniquePointer<T> prepared(allocators::IAllocator& allocator, const AmdUvd6AvcDecoder::Engine& engine, const DecoderConfig& config) {
  UniquePointer<T> session = UniquePointer<T>::make(allocator, allocator, engine, config);
  if (!session || !session->prepare()) return UniquePointer<T>();
  return session;
}

}  // namespace

AmdVideoUvdCodecDevice::AmdVideoUvdCodecDevice(allocators::IAllocator& allocator, driver::ITimeSource& time)
    : SoftwareVideoCodec(allocator, /*hardware_engine=*/true), allocator_(allocator), time_(time), encode_(allocator, time), uvd_enc_(allocator, time) {
  refresh_summary("decode engine not set up");
}

AmdVideoUvdCodecDevice::~AmdVideoUvdCodecDevice() {
  disable_decode();
  disable_encode();
  disable_uvd_encode();
}

void AmdVideoUvdCodecDevice::refresh_summary(const char* note) {
  decode_note_ = note;
  summary_.assign("AMD UVD ");
  summary_.append_uint(uvd_.major);
  summary_.append(".");
  summary_.append_uint(uvd_.minor);
  summary_.append(": ");
  summary_.append(note);
  const uint32_t ready = info_.accelerated_decode_codecs;
  if (ready != 0) {
    summary_.append("; on the engine:");
    for (VideoCodec codec : kEngineCodecs) {
      if ((ready & codec_mask(codec)) == 0) continue;
      summary_.append(" ");
      summary_.append(codec_label(codec));
    }
    if (hevc10_ready_) summary_.append(" (H.265 Main 10)");
    if (vc1_interlaced_ready_) summary_.append(" (VC-1 interlaced)");
  }
  if (uvd_enc_.configured()) {
    summary_.append("; UVD-ENC: ");
    summary_.append(uvd_enc_.status());
  }
  const IpVersion vce = encode_.version();
  if (!vce.present()) return;
  summary_.append("; VCE ");
  summary_.append_uint(vce.major);
  summary_.append(".");
  summary_.append_uint(vce.minor);
  summary_.append(": ");
  summary_.append(encode_.status());
}

void AmdVideoUvdCodecDevice::refresh_encode_codecs() {
  const uint32_t codecs = (encode_.ready() ? codec_mask(VideoCodec::H264) : 0u) | (uvd_enc_.ready() ? codec_mask(VideoCodec::Hevc) : 0u);
  __atomic_store_n(&info_.accelerated_encode_codecs, codecs, __ATOMIC_RELEASE);
}

bool AmdVideoUvdCodecDevice::decode_running() const { return ring_ && !ring_->wedged(); }

void AmdVideoUvdCodecDevice::tear_down() {
  __atomic_store_n(&info_.accelerated_decode_codecs, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&hevc10_ready_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&vc1_interlaced_ready_, false, __ATOMIC_RELEASE);
  ring_.reset();
  bridge_.reset();
  resolver_ = AmdVideoWindowResolver();
  work_ = AmdVcnWorkMemory();
  engine_ = AmdUvd6AvcDecoder::Engine();
}

void AmdVideoUvdCodecDevice::disable_decode() {
  kernel::ScopedMutex guard(mutex_);
  const bool was_set_up = ring_ != nullptr;
  tear_down();
  if (was_set_up) refresh_summary("decode engine given up");
}

// A session on the engine, counted while it is open: the device makes its AmdUvd6Ring again only when none is (recover_refused_ring). The
// session itself is closed (its destroy message sent) before the count drops.
class AmdVideoUvdCodecDevice::Session final : public IVideoDecoder {
 public:
  Session(UniquePointer<IVideoDecoder> inner, uint32_t* open) : inner_(util::move(inner)), open_(open) { __atomic_add_fetch(open_, 1, __ATOMIC_ACQ_REL); }
  ~Session() {
    inner_.reset();
    __atomic_sub_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  VideoCodec codec() const override { return inner_->codec(); }
  SubmitResult submit(const VideoPacket& packet) override { return inner_->submit(packet); }
  bool receive(VideoFrame* frame) override { return inner_->receive(frame); }
  void flush() override { inner_->flush(); }
  void reset() override { inner_->reset(); }
  VideoFormat output_format() const override { return inner_->output_format(); }
  VideoCodecStatistics statistics() const override { return inner_->statistics(); }

 private:
  UniquePointer<IVideoDecoder> inner_;
  uint32_t* open_;
};

bool AmdVideoUvdCodecDevice::recover_refused_ring() {
  if (!ring_ || !bridge_) [[unlikely]] return false;
  if (!ring_->wedged()) return true;
  if (!bridge_->last_failure_refused()) return false;   // the engine itself did not finish: the family unit resets it
  // No session is open, so nothing else holds the ring or a piece of the work memory.
  bridge_->release_sessions();
  work_.reset();
  UniquePointer<AmdUvd6Ring> fresh = UniquePointer<AmdUvd6Ring>::make(allocator_, *bridge_, bridge_->clock(), bridge_->ring_memory());
  if (!fresh) [[unlikely]] return false;
  ring_ = util::move(fresh);
  engine_.ring = ring_.get();
  return true;
}

AmdVideoUvdCodecDevice::TestOutcome AmdVideoUvdCodecDevice::outcome(bool passed) {
  if (ring_->wedged() && !recover_refused_ring()) [[unlikely]] return TestOutcome::Wedged;
  return passed && !ring_->wedged() ? TestOutcome::Passed : TestOutcome::Failed;
}

AmdVideoUvdCodecDevice::TestOutcome AmdVideoUvdCodecDevice::self_test(VideoCodec codec) {
  AmdUvd6AvcDecoder::Engine engine = engine_;
  engine.stream_handle = ++next_stream_handle_;
  AmdVcnSelfTest::Result result = AmdVcnSelfTest::Result::SessionRefused;
  {
    // (Each session is closed, its destroy message sent, before the outcome is read.)
    DecoderConfig config;
    config.codec = codec;
    config.output = PixelFormat::I420;
    switch (codec) {
      case VideoCodec::H264: {
        AmdUvd6AvcDecoder session(allocator_, engine, config);
        if (session.prepare()) result = AmdVcnSelfTest::run_h264_session(allocator_, session, ring_wedged, ring_.get());
        break;
      }
      case VideoCodec::Hevc: {
        AmdUvd6HevcDecoder session(allocator_, engine, config);
        if (session.prepare())
          result = AmdVcnSelfTest::run_hevc_session(allocator_, session, ring_wedged, ring_.get(), decoded_by<AmdUvd6HevcDecoder>, &session);
        break;
      }
      case VideoCodec::Mpeg2: {
        AmdUvd6Mpeg2Decoder session(allocator_, engine, config);
        if (session.prepare())
          result = AmdVcnSelfTest::run_mpeg2_session(allocator_, session, ring_wedged, ring_.get(), decoded_by<AmdUvd6Mpeg2Decoder>, &session);
        break;
      }
      case VideoCodec::Vc1: {
        Vc1Host host(allocator_, engine, /*interlace=*/false);
        result = AmdVcnSelfTest::run_vc1_sessions(allocator_, host);
        break;
      }
      default: {
        AmdUvd6Mpeg4Decoder session(allocator_, engine, config);
        if (session.prepare())
          result = AmdVcnSelfTest::run_mpeg4_session(allocator_, session, ring_wedged, ring_.get(), decoded_by<AmdUvd6Mpeg4Decoder>, &session);
        break;
      }
    }
  }
  return outcome(result == AmdVcnSelfTest::Result::Passed);
}

AmdVideoUvdCodecDevice::TestOutcome AmdVideoUvdCodecDevice::hevc10_test() {
  AmdUvd6AvcDecoder::Engine engine = engine_;
  engine.stream_handle = ++next_stream_handle_;
  AmdVcnSelfTest::Result result = AmdVcnSelfTest::Result::SessionRefused;
  {
    DecoderConfig config;
    config.codec = VideoCodec::Hevc;
    config.output = PixelFormat::P010;
    AmdUvd6HevcDecoder session(allocator_, engine, config);
    AmdVcnSelfTest::Md5PlaneHasher hasher;
    session.allow_deep(true);
    session.set_plane_hasher(&hasher);
    if (session.prepare())
      result = AmdVcnSelfTest::run_hevc10_session(allocator_, session, ring_wedged, ring_.get(), decoded_by<AmdUvd6HevcDecoder>, hevc_hashes,
                                                  &session);
  }
  return outcome(result == AmdVcnSelfTest::Result::Passed);
}

AmdVideoUvdCodecDevice::TestOutcome AmdVideoUvdCodecDevice::vc1_interlaced_test() {
  AmdUvd6AvcDecoder::Engine engine = engine_;
  engine.stream_handle = ++next_stream_handle_;
  AmdVcnSelfTest::Result result;
  {
    Vc1Host host(allocator_, engine, /*interlace=*/true);
    result = AmdVcnSelfTest::run_vc1_interlaced_sessions(allocator_, host);
  }
  return outcome(result == AmdVcnSelfTest::Result::Passed);
}

DecodeEnable AmdVideoUvdCodecDevice::enable_decode(const AmdVideoUvdDeviceConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  tear_down();
  __atomic_store_n(&table_codecs_, 0u, __ATOMIC_RELEASE);
  if (static_cast<uint32_t>(config.chip) >= static_cast<uint32_t>(Chip::Count)) [[unlikely]] {
    uvd_ = IpVersion{};
    refresh_summary("no chip");
    return DecodeEnable::BadConfig;
  }
  uvd_ = chip_video(config.chip).uvd;
  model_ = uvd_model(uvd_);
  DecodeIbRegs probe;
  if (!uvd_decode_ib_regs(model_, &probe)) [[unlikely]] {
    refresh_summary("no UVD decode ring a session here can use");
    return DecodeEnable::BadConfig;
  }

  const CapsPair caps = video_caps(config.chip);
  uint32_t table = 0;
  for (VideoCodec codec : kEngineCodecs) table |= caps.decode[caps_codec(codec)].valid ? codec_mask(codec) : 0u;
  __atomic_store_n(&table_codecs_, table, __ATOMIC_RELEASE);
  if ((table & codec_mask(VideoCodec::H264)) == 0) [[unlikely]] {
    refresh_summary("the engine decodes nothing a session here runs");
    return DecodeEnable::NoDecode;
  }

  if (!work_.configure(config.mapper, config.work_gpu, config.work_physical, config.work_bytes)) [[unlikely]] {
    tear_down();
    refresh_summary("no work memory for decoding");
    return DecodeEnable::BadConfig;
  }
  const bool vm_mode = uvd_vm_mode(config.chip);
  if (!vm_mode) {
    // The checker reads the messages and checks every buffer against the work memory, mapped for the CPU as a whole.
    MmioRegion window;
    if (!config.mapper->map_registers(config.work_physical, config.work_bytes, &window) || window.length() < config.work_bytes) [[unlikely]] {
      tear_down();
      refresh_summary("the work memory cannot be mapped");
      return DecodeEnable::BadConfig;
    }
    resolver_ = AmdVideoWindowResolver(config.work_gpu, window);
  }

  bridge_ = UniquePointer<AmdVideoUvdDecodeBridge>::make(allocator_, time_);
  if (!bridge_) [[unlikely]] {
    tear_down();
    refresh_summary("out of memory");
    return DecodeEnable::NoMemory;
  }
  AmdVideoUvdBridgeConfig bridge_config;
  bridge_config.model = model_;
  bridge_config.vm_mode = vm_mode;
  bridge_config.ring = config.ring;
  bridge_config.vcpu_buffer = config.vcpu_buffer;
  bridge_config.context_buffer = config.context_buffer;
  bridge_config.max_sessions = config.max_sessions;
  bridge_config.resolver = vm_mode ? nullptr : &resolver_;
  const BridgeStatus bridge_status = bridge_->init(allocator_, bridge_config);
  if (bridge_status != BridgeStatus::Ok) [[unlikely]] {
    tear_down();
    refresh_summary(bridge_status == BridgeStatus::NoMemory ? "out of memory" : "no decode ring for this UVD version");
    return bridge_status == BridgeStatus::NoMemory ? DecodeEnable::NoMemory : DecodeEnable::BadConfig;
  }
  ring_ = UniquePointer<AmdUvd6Ring>::make(allocator_, *bridge_, bridge_->clock(), bridge_->ring_memory());
  if (!ring_) [[unlikely]] {
    tear_down();
    refresh_summary("out of memory");
    return DecodeEnable::NoMemory;
  }
  engine_.ring = ring_.get();
  engine_.memory = &work_;
  engine_.stream_handle = 1;

  uint32_t ready = 0;
  bool hevc10 = false, vc1_interlaced = false;
  for (VideoCodec codec : kEngineCodecs) {
    if ((table & codec_mask(codec)) == 0) continue;
    TestOutcome tested = self_test(codec);
    if (tested == TestOutcome::Passed && codec == VideoCodec::Hevc) {
      const TestOutcome deep = hevc10_test();
      hevc10 = deep == TestOutcome::Passed;
      tested = deep == TestOutcome::Wedged ? deep : tested;
    }
    if (tested == TestOutcome::Passed && codec == VideoCodec::Vc1) {
      const TestOutcome interlaced = vc1_interlaced_test();
      vc1_interlaced = interlaced == TestOutcome::Passed;
      tested = interlaced == TestOutcome::Wedged ? interlaced : tested;
    }
    if (tested == TestOutcome::Wedged) [[unlikely]] {
      tear_down();
      refresh_summary("a self-test job never finished; everything runs on the CPU");
      return DecodeEnable::EngineFailed;
    }
    if (tested == TestOutcome::Failed && codec == VideoCodec::H264) [[unlikely]] {
      tear_down();
      refresh_summary("the H.264 self-test failed; everything runs on the CPU");
      return DecodeEnable::TestFailed;
    }
    ready |= tested == TestOutcome::Passed ? codec_mask(codec) : 0u;
  }
  __atomic_store_n(&hevc10_ready_, hevc10, __ATOMIC_RELEASE);
  __atomic_store_n(&vc1_interlaced_ready_, vc1_interlaced, __ATOMIC_RELEASE);
  __atomic_store_n(&info_.accelerated_decode_codecs, ready, __ATOMIC_RELEASE);
  refresh_summary("decode engine running (self-tests passed)");
  return DecodeEnable::Enabled;
}

UniquePointer<IVideoDecoder> AmdVideoUvdCodecDevice::engine_session(const DecoderConfig& config) {
  AmdUvd6AvcDecoder::Engine engine = engine_;
  engine.stream_handle = ++next_stream_handle_;
  switch (config.codec) {
    case VideoCodec::H264: return UniquePointer<IVideoDecoder>(prepared<AmdUvd6AvcDecoder>(allocator_, engine, config));
    case VideoCodec::Mpeg2: return UniquePointer<IVideoDecoder>(prepared<AmdUvd6Mpeg2Decoder>(allocator_, engine, config));
    case VideoCodec::Mpeg4: return UniquePointer<IVideoDecoder>(prepared<AmdUvd6Mpeg4Decoder>(allocator_, engine, config));
    case VideoCodec::Hevc: {
      UniquePointer<AmdUvd6HevcDecoder> session = UniquePointer<AmdUvd6HevcDecoder>::make(allocator_, allocator_, engine, config);
      if (!session) [[unlikely]] return UniquePointer<IVideoDecoder>();
      session->allow_deep(hevc10_ready_);
      if (!session->prepare()) return UniquePointer<IVideoDecoder>();
      return UniquePointer<IVideoDecoder>(util::move(session));
    }
    case VideoCodec::Vc1: {
      UniquePointer<AmdUvd6Vc1Decoder> session = UniquePointer<AmdUvd6Vc1Decoder>::make(allocator_, allocator_, engine, config);
      if (!session) [[unlikely]] return UniquePointer<IVideoDecoder>();
      session->allow_interlace(vc1_interlaced_ready_);
      if (!session->prepare()) return UniquePointer<IVideoDecoder>();
      return UniquePointer<IVideoDecoder>(util::move(session));
    }
    default: return UniquePointer<IVideoDecoder>();
  }
}

UniquePointer<IVideoDecoder> AmdVideoUvdCodecDevice::create_decoder(const DecoderConfig& config) {
  {
    kernel::ScopedMutex guard(mutex_);
    const uint32_t ready = info_.accelerated_decode_codecs;
    // A ring a refused job wedged is made again once the last engine session is closed.
    if (ring_ && ring_->wedged() && open_engine_sessions() == 0) (void)recover_refused_ring();
    if ((ready & codec_mask(config.codec)) != 0 && ring_ && !ring_->wedged()) {
      UniquePointer<IVideoDecoder> session = engine_session(config);
      if (session) {
        UniquePointer<Session> counted = UniquePointer<Session>::make(allocator_, util::move(session), &open_sessions_);
        if (counted) return UniquePointer<IVideoDecoder>(util::move(counted));
      }
    }
  }
  return SoftwareVideoCodec::create_decoder(config);
}

EncodeEnable AmdVideoUvdCodecDevice::enable_encode(const AmdVideoVceEncodeConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_and_fetch(&info_.accelerated_encode_codecs, ~codec_mask(VideoCodec::H264), __ATOMIC_ACQ_REL);
  const EncodeEnable result = encode_.enable(config);
  refresh_encode_codecs();
  refresh_summary(decode_note_);
  return result;
}

void AmdVideoUvdCodecDevice::disable_encode() {
  kernel::ScopedMutex guard(mutex_);
  encode_.disable();
  refresh_encode_codecs();
  refresh_summary(decode_note_);
}

EncodeEnable AmdVideoUvdCodecDevice::enable_uvd_encode(const AmdVideoUvdEncConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_and_fetch(&info_.accelerated_encode_codecs, ~codec_mask(VideoCodec::Hevc), __ATOMIC_ACQ_REL);
  const EncodeEnable result = uvd_enc_.enable(config);
  refresh_encode_codecs();
  refresh_summary(decode_note_);
  return result;
}

void AmdVideoUvdCodecDevice::disable_uvd_encode() {
  kernel::ScopedMutex guard(mutex_);
  uvd_enc_.disable();
  refresh_encode_codecs();
  refresh_summary(decode_note_);
}

UniquePointer<IVideoEncoder> AmdVideoUvdCodecDevice::create_encoder(const EncoderConfig& config) {
  // H.264 on VCE, H.265 on UVD-ENC; each engine refuses the other codec.
  UniquePointer<IVideoEncoder> session = config.codec == VideoCodec::Hevc ? uvd_enc_.create_encoder(config) : encode_.create_encoder(config);
  if (session) return session;
  return SoftwareVideoCodec::create_encoder(config);
}

}  // namespace hardware::amd_video
