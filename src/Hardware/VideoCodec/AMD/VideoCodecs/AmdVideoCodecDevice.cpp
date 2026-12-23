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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnAv1Decoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnHevcDecoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnMpeg2Decoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnSelfTest.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnVc1Decoder.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnVp9Decoder.hpp"

namespace hardware::amd_video {

namespace {

// The capability-table entry of a codec a session here can run (1.3, AMDGPU_INFO_VIDEO_CAPS).
CapsCodec caps_codec(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::H264: return CapsCodec::Avc;
    case VideoCodec::Hevc: return CapsCodec::Hevc;
    case VideoCodec::Vp9: return CapsCodec::Vp9;
    case VideoCodec::Av1: return CapsCodec::Av1;
    case VideoCodec::Mpeg2: return CapsCodec::Mpeg2;
    default: return CapsCodec::Vc1;
  }
}

const char* codec_label(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::H264: return "H.264";
    case VideoCodec::Hevc: return "H.265";
    case VideoCodec::Vp9: return "VP9";
    case VideoCodec::Av1: return "AV1";
    case VideoCodec::Mpeg2: return "MPEG-2";
    default: return "VC-1";
  }
}

// A session of type T for the engine, prepared; empty when it cannot be made or the stream is refused (the caller goes to the CPU).
template <class T>
UniquePointer<IVideoDecoder> engine_session(allocators::IAllocator& allocator, const AmdVcnAvcDecoder::Engine& engine, const DecoderConfig& config) {
  UniquePointer<T> session = UniquePointer<T>::make(allocator, allocator, engine, config);
  if (!session || !session->prepare()) return UniquePointer<IVideoDecoder>();
  return UniquePointer<IVideoDecoder>(util::move(session));
}

}  // namespace

const char* decode_enable_name(DecodeEnable result) {
  switch (result) {
    case DecodeEnable::Enabled: return "enabled";
    case DecodeEnable::BadConfig: return "bad configuration";
    case DecodeEnable::NoMemory: return "out of memory";
    case DecodeEnable::NoDecode: return "no codec to decode on the engine";
    case DecodeEnable::TestFailed: return "H.264 self-test failed";
    case DecodeEnable::EngineFailed: return "the engine did not finish a self-test job";
  }
  return "unknown";
}

AmdVideoCodecDevice::AmdVideoCodecDevice(allocators::IAllocator& allocator, driver::ITimeSource& time)
    : SoftwareVideoCodec(allocator, /*hardware_engine=*/true), allocator_(allocator), time_(time), encode_(allocator, time) {
  refresh_summary("decode engine not set up");
}

AmdVideoCodecDevice::~AmdVideoCodecDevice() {
  disable_decode();
  disable_encode();
}

void AmdVideoCodecDevice::refresh_summary(const char* note) {
  decode_note_ = note;
  summary_.assign("AMD VCN ");
  summary_.append_uint(vcn_.major);
  summary_.append(".");
  summary_.append_uint(vcn_.minor);
  summary_.append(".");
  summary_.append_uint(vcn_.revision);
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
  }
  summary_.append("; encoder: ");
  summary_.append(encode_.status());
}

bool AmdVideoCodecDevice::decode_running() const { return ring_ && !ring_->wedged(); }

void AmdVideoCodecDevice::tear_down() {
  __atomic_store_n(&info_.accelerated_decode_codecs, 0u, __ATOMIC_RELEASE);
  ring_.reset();
  bridge_.reset();
  work_ = AmdVcnWorkMemory();
  engine_ = AmdVcnAvcDecoder::Engine();
}

void AmdVideoCodecDevice::disable_decode() {
  kernel::ScopedMutex guard(mutex_);
  const bool was_set_up = ring_ != nullptr;
  tear_down();
  if (was_set_up) refresh_summary("decode engine given up");
}

AmdVideoCodecDevice::TestOutcome AmdVideoCodecDevice::self_test(VideoCodec codec) {
  AmdVcnAvcDecoder::Engine engine = engine_;
  engine.stream_handle = ++next_stream_handle_;
  AmdVcnSelfTest::Result result;
  switch (codec) {
    case VideoCodec::H264: result = AmdVcnSelfTest::run(allocator_, engine); break;
    case VideoCodec::Hevc: result = AmdVcnSelfTest::run_hevc(allocator_, engine); break;
    case VideoCodec::Vp9: result = AmdVcnSelfTest::run_vp9(allocator_, engine); break;
    case VideoCodec::Av1: result = AmdVcnSelfTest::run_av1(allocator_, engine); break;
    case VideoCodec::Mpeg2: result = AmdVcnSelfTest::run_mpeg2(allocator_, engine); break;
    default: result = AmdVcnSelfTest::run_vc1(allocator_, engine); break;
  }
  if (ring_->wedged()) [[unlikely]] return TestOutcome::Wedged;
  return result == AmdVcnSelfTest::Result::Passed ? TestOutcome::Passed : TestOutcome::Failed;
}

DecodeEnable AmdVideoCodecDevice::enable_decode(const AmdVideoCodecDeviceConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  tear_down();
  vcn_ = config.vcn;
  __atomic_store_n(&table_codecs_, 0u, __ATOMIC_RELEASE);

  CapsPair caps;
  if (!video_caps(config.vcn, config.instance, config.codec_disable_mask, &caps)) [[unlikely]] {
    refresh_summary("no capability table for this VCN version");
    return DecodeEnable::BadConfig;
  }
  uint32_t table = 0;
  for (VideoCodec codec : kEngineCodecs) table |= caps.decode[caps_codec(codec)].valid ? codec_mask(codec) : 0u;
  __atomic_store_n(&table_codecs_, table, __ATOMIC_RELEASE);
  if ((table & codec_mask(VideoCodec::H264)) == 0) {
    refresh_summary("the engine decodes nothing a session here runs");
    return DecodeEnable::NoDecode;
  }

  bridge_ = UniquePointer<AmdVideoDecodeBridge>::make(allocator_, time_);
  if (!bridge_) [[unlikely]] {
    refresh_summary("out of memory");
    return DecodeEnable::NoMemory;
  }
  AmdVideoDecodeBridgeConfig bridge_config;
  bridge_config.model = vcn_model(config.vcn);
  bridge_config.instance = config.instance;
  bridge_config.ring = config.ring;
  bridge_config.signature = config.signature;
  const BridgeStatus bridge_status = bridge_->init(allocator_, bridge_config);
  if (bridge_status != BridgeStatus::Ok) [[unlikely]] {
    bridge_.reset();
    refresh_summary(bridge_status == BridgeStatus::NoMemory ? "out of memory" : "no decode ring for this VCN version");
    return bridge_status == BridgeStatus::NoMemory ? DecodeEnable::NoMemory : DecodeEnable::BadConfig;
  }
  if (!work_.configure(config.mapper, config.work_gpu, config.work_physical, config.work_bytes)) [[unlikely]] {
    tear_down();
    refresh_summary("no work memory for decoding");
    return DecodeEnable::BadConfig;
  }
  ring_ = UniquePointer<AmdVcn1Ring>::make(allocator_, *bridge_, bridge_->clock(), bridge_->ring_memory());
  if (!ring_) [[unlikely]] {
    tear_down();
    refresh_summary("out of memory");
    return DecodeEnable::NoMemory;
  }
  engine_.ring = ring_.get();
  engine_.memory = &work_;
  engine_.stream_handle = 1;

  uint32_t ready = 0;
  for (VideoCodec codec : kEngineCodecs) {
    if ((table & codec_mask(codec)) == 0) continue;
    const TestOutcome outcome = self_test(codec);
    if (outcome == TestOutcome::Wedged) [[unlikely]] {
      // A job never finished: nothing more goes to this engine until the family unit has reset it and enables decoding again.
      tear_down();
      refresh_summary("a self-test job never finished; everything runs on the CPU");
      return DecodeEnable::EngineFailed;
    }
    if (outcome == TestOutcome::Failed && codec == VideoCodec::H264) [[unlikely]] {
      tear_down();
      refresh_summary("the H.264 self-test failed; everything runs on the CPU");
      return DecodeEnable::TestFailed;
    }
    ready |= outcome == TestOutcome::Passed ? codec_mask(codec) : 0u;
  }
  __atomic_store_n(&info_.accelerated_decode_codecs, ready, __ATOMIC_RELEASE);
  refresh_summary("decode engine running (self-tests passed)");
  return DecodeEnable::Enabled;
}

UniquePointer<IVideoDecoder> AmdVideoCodecDevice::create_decoder(const DecoderConfig& config) {
  {
    kernel::ScopedMutex guard(mutex_);
    const uint32_t ready = info_.accelerated_decode_codecs;
    if ((ready & codec_mask(config.codec)) != 0 && ring_ && !ring_->wedged()) {
      AmdVcnAvcDecoder::Engine engine = engine_;
      engine.stream_handle = ++next_stream_handle_;
      UniquePointer<IVideoDecoder> session;
      switch (config.codec) {
        case VideoCodec::H264: session = engine_session<AmdVcnAvcDecoder>(allocator_, engine, config); break;
        case VideoCodec::Hevc: session = engine_session<AmdVcnHevcDecoder>(allocator_, engine, config); break;
        case VideoCodec::Vp9: session = engine_session<AmdVcnVp9Decoder>(allocator_, engine, config); break;
        case VideoCodec::Av1: session = engine_session<AmdVcnAv1Decoder>(allocator_, engine, config); break;
        case VideoCodec::Mpeg2: session = engine_session<AmdVcnMpeg2Decoder>(allocator_, engine, config); break;
        case VideoCodec::Vc1: session = engine_session<AmdVcnVc1Decoder>(allocator_, engine, config); break;
        default: break;
      }
      if (session) return session;
    }
  }
  return SoftwareVideoCodec::create_decoder(config);
}

EncodeEnable AmdVideoCodecDevice::enable_encode(const AmdVideoVcnEncodeConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&info_.accelerated_encode_codecs, 0u, __ATOMIC_RELEASE);
  const EncodeEnable result = encode_.enable(config);
  if (result == EncodeEnable::Enabled) __atomic_store_n(&info_.accelerated_encode_codecs, encode_.codecs(), __ATOMIC_RELEASE);
  refresh_summary(decode_note_);
  return result;
}

void AmdVideoCodecDevice::disable_encode() {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&info_.accelerated_encode_codecs, 0u, __ATOMIC_RELEASE);
  encode_.disable();
  refresh_summary(decode_note_);
}

UniquePointer<IVideoEncoder> AmdVideoCodecDevice::create_encoder(const EncoderConfig& config) {
  UniquePointer<IVideoEncoder> session = encode_.create_encoder(config);
  if (session) return session;
  return SoftwareVideoCodec::create_encoder(config);
}

}  // namespace hardware::amd_video
