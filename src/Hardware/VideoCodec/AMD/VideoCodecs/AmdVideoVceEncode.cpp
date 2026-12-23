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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVceEncode.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeSelfTest.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::amd_video {

// A session on the engine, counted while it is open: the engine makes its AmdVce3Ring again only when none is. The inner session is closed
// (its destroy task sent) before the count drops.
class AmdVideoVceEncodeEngine::Session final : public IVideoEncoder {
 public:
  Session(UniquePointer<AmdVce3Encoder> inner, uint32_t* open) : inner_(util::move(inner)), open_(open) {
    __atomic_add_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  ~Session() {
    inner_.reset();
    __atomic_sub_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  VideoCodec codec() const override { return inner_->codec(); }
  SubmitResult submit(const VideoFrame& frame) override { return inner_->submit(frame); }
  bool receive(VideoPacket* packet) override { return inner_->receive(packet); }
  void flush() override { inner_->flush(); }
  VideoCodecStatistics statistics() const override { return inner_->statistics(); }

 private:
  UniquePointer<AmdVce3Encoder> inner_;
  uint32_t* open_;
};

AmdVideoVceEncodeEngine::AmdVideoVceEncodeEngine(allocators::IAllocator& allocator, driver::ITimeSource& time)
    : allocator_(allocator), time_(time) {}

AmdVideoVceEncodeEngine::~AmdVideoVceEncodeEngine() { disable(); }

bool AmdVideoVceEncodeEngine::running() const { return ring_ && !ring_->wedged(); }

void AmdVideoVceEncodeEngine::tear_down() {
  __atomic_store_n(&ready_, false, __ATOMIC_RELEASE);
  ring_.reset();
  bridge_.reset();
  resolver_ = AmdVideoWindowResolver();
  work_ = AmdVcnWorkMemory();
  caps_ = CodecCap();
}

void AmdVideoVceEncodeEngine::disable() {
  kernel::ScopedMutex guard(mutex_);
  const bool was_set_up = ring_ != nullptr;
  tear_down();
  if (was_set_up) set_status("encode engine given up");
}

bool AmdVideoVceEncodeEngine::recover_refused_ring() {
  if (!ring_ || !bridge_) [[unlikely]] return false;
  if (!ring_->wedged()) return true;
  if (!bridge_->last_failure_refused()) return false;   // the engine itself did not finish: the family unit resets it
  bridge_->release_sessions();
  work_.reset();
  UniquePointer<AmdVce3Ring> fresh =
      UniquePointer<AmdVce3Ring>::make(allocator_, *bridge_, bridge_->clock(), bridge_->ring_memory(), 0u, AmdVideoVceEncodeBridge::kRingHarvest);
  if (!fresh) [[unlikely]] return false;
  ring_ = util::move(fresh);
  return true;
}

AmdVideoVceEncodeEngine::TestOutcome AmdVideoVceEncodeEngine::self_test() {
  bool passed = false;
  {
    // (The session is closed, its destroy task sent, before the outcome is read.)
    EncoderConfig config;
    config.codec = VideoCodec::H264;
    config.width = kSelfTestWidth;
    config.height = kSelfTestHeight;
    config.input = PixelFormat::I420;
    config.quality = 75;
    config.keyframe_interval = kSelfTestPictures;
    AmdVce3Encoder::Engine engine;
    engine.ring = ring_.get();
    engine.memory = &work_;
    engine.stream_handle = ++next_stream_handle_;
    AmdVce3Encoder session(allocator_, engine, config);
    H264Decoder decoder(allocator_);
    VideoFrameBuffer source(allocator_);
    if (session.prepare() && source.allocate({kSelfTestWidth, kSelfTestHeight, PixelFormat::I420})) {
      passed = true;
      for (uint32_t i = 0; passed && i < kSelfTestPictures; ++i) {
        paint_encode_test_picture(source, kSelfTestWidth, kSelfTestHeight, i);
        VideoPacket packet;
        VideoFrame out;
        passed = session.submit(source.frame(int64_t{i} * 1000, i == 0)) == SubmitResult::Accepted && session.receive(&packet) &&
                 packet.data.size() != 0 && packet.keyframe == (i == 0) && decoder.decode(packet.data, packet.pts_us);
        if (passed && !decoder.receive(&out)) {
          decoder.flush();
          passed = decoder.receive(&out);
        }
        passed = passed && out.format.width == kSelfTestWidth && out.format.height == kSelfTestHeight &&
                 encode_luma_error(source.frame(0, true), out, kSelfTestWidth, kSelfTestHeight) <= kMaxSelfTestError;
      }
    }
  }
  if (ring_->wedged() && !recover_refused_ring()) [[unlikely]] return TestOutcome::Wedged;
  return passed && !ring_->wedged() ? TestOutcome::Passed : TestOutcome::Failed;
}

EncodeEnable AmdVideoVceEncodeEngine::enable(const AmdVideoVceEncodeConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  tear_down();
  if (static_cast<uint32_t>(config.chip) >= static_cast<uint32_t>(Chip::Count) || !config.ring) [[unlikely]] {
    vce_ = IpVersion{};
    set_status("no chip or no VCE ring");
    return EncodeEnable::BadConfig;
  }
  vce_ = chip_video(config.chip).vce;
  const VceModel model = vce_model(vce_);
  if (model == VceModel::None) [[unlikely]] {
    set_status("the chip has no VCE");
    return EncodeEnable::BadConfig;
  }
  const CodecCap avc = video_caps(config.chip).encode[CapsCodec::Avc];
  if (!avc.valid) [[unlikely]] {
    set_status("the engine encodes nothing a session here runs");
    return EncodeEnable::NoEncode;
  }
  if (!work_.configure(config.mapper, config.work_gpu, config.work_physical, config.work_bytes)) [[unlikely]] {
    tear_down();
    set_status("no work memory for encoding");
    return EncodeEnable::BadConfig;
  }
  const bool vm_mode = vce_vm_mode(config.chip);
  if (!vm_mode) {
    // The checker relocates every buffer against the work memory, mapped for the CPU as a whole.
    MmioRegion window;
    if (!config.mapper->map_registers(config.work_physical, config.work_bytes, &window) || window.length() < config.work_bytes) [[unlikely]] {
      tear_down();
      set_status("the work memory cannot be mapped");
      return EncodeEnable::BadConfig;
    }
    resolver_ = AmdVideoWindowResolver(config.work_gpu, window);
  }

  bridge_ = UniquePointer<AmdVideoVceEncodeBridge>::make(allocator_, time_);
  if (!bridge_) [[unlikely]] {
    tear_down();
    set_status("out of memory");
    return EncodeEnable::NoMemory;
  }
  AmdVideoVceBridgeConfig bridge_config;
  bridge_config.model = model;
  bridge_config.vm_mode = vm_mode;
  bridge_config.hw_config_allowed = vce_hw_config_allowed(config.chip);
  bridge_config.ring = config.ring;
  bridge_config.resolver = vm_mode ? nullptr : &resolver_;
  const BridgeStatus bridge_status = bridge_->init(allocator_, bridge_config);
  if (bridge_status != BridgeStatus::Ok) [[unlikely]] {
    tear_down();
    set_status(bridge_status == BridgeStatus::NoMemory ? "out of memory" : "no VCE ring of this chip's mode");
    return bridge_status == BridgeStatus::NoMemory ? EncodeEnable::NoMemory : EncodeEnable::BadConfig;
  }
  ring_ = UniquePointer<AmdVce3Ring>::make(allocator_, *bridge_, bridge_->clock(), bridge_->ring_memory(), 0u, AmdVideoVceEncodeBridge::kRingHarvest);
  if (!ring_) [[unlikely]] {
    tear_down();
    set_status("out of memory");
    return EncodeEnable::NoMemory;
  }
  caps_ = avc;

  switch (self_test()) {
    case TestOutcome::Passed: break;
    case TestOutcome::Wedged:
      tear_down();
      set_status("an encode self-test job never finished; encoding runs on the CPU");
      return EncodeEnable::EngineFailed;
    case TestOutcome::Failed:
      tear_down();
      set_status("the H.264 encode self-test failed; encoding runs on the CPU");
      return EncodeEnable::TestFailed;
  }
  __atomic_store_n(&ready_, true, __ATOMIC_RELEASE);
  set_status("H.264 encode on the engine (self-test passed)");
  return EncodeEnable::Enabled;
}

UniquePointer<IVideoEncoder> AmdVideoVceEncodeEngine::create_encoder(const EncoderConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_ || !ring_ || config.codec != VideoCodec::H264) return UniquePointer<IVideoEncoder>();
  // A ring a refused job wedged is made again once the last session is closed.
  if (ring_->wedged() && open_sessions() == 0) (void)recover_refused_ring();
  if (ring_->wedged()) return UniquePointer<IVideoEncoder>();
  // 1.3: the table's largest picture.
  if (config.width > caps_.max_width || config.height > caps_.max_height) return UniquePointer<IVideoEncoder>();
  if (caps_.max_pixels_per_frame != 0 && uint64_t{config.width} * config.height > caps_.max_pixels_per_frame) return UniquePointer<IVideoEncoder>();
  AmdVce3Encoder::Engine engine;
  engine.ring = ring_.get();
  engine.memory = &work_;
  engine.stream_handle = ++next_stream_handle_;
  UniquePointer<AmdVce3Encoder> session = UniquePointer<AmdVce3Encoder>::make(allocator_, allocator_, engine, config);
  if (!session || !session->prepare()) return UniquePointer<IVideoEncoder>();
  UniquePointer<Session> counted = UniquePointer<Session>::make(allocator_, util::move(session), &open_sessions_);
  if (!counted) [[unlikely]] return UniquePointer<IVideoEncoder>();
  return UniquePointer<IVideoEncoder>(util::move(counted));
}

}  // namespace hardware::amd_video
