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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideoCodec.hpp"

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Utility/Move.hpp"

namespace hardware::amd_navi4x {

namespace av = amd_video;

const char* video_codec_state_name(VideoCodecState state) {
  switch (state) {
    case VideoCodecState::kDown: return "down";
    case VideoCodecState::kNoInstance: return "no VCN instance running";
    case VideoCodecState::kNoMemory: return "no work memory";
    case VideoCodecState::kUp: return "up";
  }
  return "unknown";
}

// --- state ---------------------------------------------------------------------------------------------------------------------------------------

struct AmdNavi4xVideoCodec::Session {
  explicit Session(allocators::IAllocator& allocator) : codec_config(allocator), out(allocator) {}

  kernel::Mutex lock;
  bool decoder = true;
  DecoderConfig decode;
  EncoderConfig encode;
  ByteBuffer codec_config;          // DecoderConfig::codec_config, kept for opening the real session again
  UniquePointer<IVideoDecoder> dec;
  UniquePointer<IVideoEncoder> enc;
  bool engine_backed = false;       // the real session was made with the engine path up, for a codec the engine runs
  VideoCodecStatistics earlier;     // the counters of the real sessions ended before, and the calls refused here
  ByteBuffer out;                   // an engine-backed session's last picture or packet, copied
};

struct AmdNavi4xVideoCodec::Core {
  Core(allocators::IAllocator& a, driver::ITimeSource& time) : allocator(a), device(a, time), sessions(a) {}

  [[nodiscard]] bool open(Session& s);   // s.lock held
  void drop(Session& s);                 // s.lock held
  void close(Session* s);

  allocators::IAllocator& allocator;
  av::AmdVideoCodecDevice device;
  kernel::Mutex transition, registry, gate;
  Hive<Session> sessions;               // registry
  bool engine = false;                  // gate: real sessions are made by the device with its engine path (else by its CPU base)
  // gate: engine-backed real sessions alive. The engine serves one session per direction (AmdVcnWorkMemory's lease), and a VCN session
  // that is refused the lease still resets the work memory when it is destroyed (AmdVcnAvcDecoder::close_session, integration request
  // R8), so a second one is never asked of the device while one lives: it goes to the CPU base directly.
  uint32_t engine_decoders = 0, engine_encoders = 0;
  // transition:
  VideoCodecState state = VideoCodecState::kDown;
  av::DecodeEnable decode = av::DecodeEnable::BadConfig;
  av::EncodeEnable encode = av::EncodeEnable::BadConfig;
  uint32_t instance = kMaxVcnInstances;
  IAmdNavi4xVideoWork* work = nullptr;
  VideoWorkMemory decode_memory, encode_memory;
  uint64_t live = 0, ended = 0;         // atomics
};

namespace {

void add(VideoCodecStatistics& to, const VideoCodecStatistics& from) {
  to.packets += from.packets;
  to.frames += from.frames;
  to.bytes += from.bytes;
  to.errors += from.errors;
}

// A picture into `buffer` with tight rows (the format's own strides); `out` then points into the buffer.
[[nodiscard]] bool copy_frame(const VideoFrame& in, ByteBuffer& buffer, VideoFrame* out) {
  if (!in.format.valid()) [[unlikely]] return false;
  const uint32_t planes = in.format.plane_count();
  uint64_t offsets[3] = {};
  uint64_t total = 0;
  for (uint32_t p = 0; p < planes; ++p) {
    if (in.plane[p] == nullptr || in.stride[p] < in.format.plane_stride(p)) [[unlikely]] return false;
    offsets[p] = total;
    total += in.format.plane_bytes(p);
  }
  buffer.clear();
  if (!buffer.append_unwritten(total)) [[unlikely]] return false;
  const ByteView to = buffer.writable_view();
  for (uint32_t p = 0; p < planes; ++p) {
    const uint32_t row = in.format.plane_stride(p);
    const uint32_t rows = in.format.plane_height(p);
    for (uint32_t y = 0; y < rows; ++y) {
      // The producer's planes are raw pointers with a stride (VideoFrame, the IVideoDecoder ABI): each row is read as one view.
      const ConstByteView source(in.plane[p] + uint64_t{y} * in.stride[p], row);
      if (!to.subview(offsets[p] + uint64_t{y} * row, row).copy_from(source)) [[unlikely]] return false;
    }
  }
  *out = in;
  const ConstByteView held = buffer.view();
  for (uint32_t p = 0; p < 3; ++p) {
    out->plane[p] = p < planes ? held.data() + offsets[p] : nullptr;
    out->stride[p] = p < planes ? in.format.plane_stride(p) : 0;
  }
  return true;
}

[[nodiscard]] bool copy_packet(const VideoPacket& in, ByteBuffer& buffer, VideoPacket* out) {
  buffer.clear();
  if (!buffer.append(in.data)) [[unlikely]] return false;
  *out = in;
  out->data = buffer.view();
  return true;
}

using Core = AmdNavi4xVideoCodec::Core;
using Session = AmdNavi4xVideoCodec::Session;

class SessionDecoder final : public IVideoDecoder {
 public:
  SessionDecoder(SharedPointer<Core> core, Session* session) : core_(util::move(core)), s_(session), codec_(session->decode.codec) {}
  ~SessionDecoder() { core_->close(s_); }
  SessionDecoder(const SessionDecoder&) = delete;
  SessionDecoder& operator=(const SessionDecoder&) = delete;

  VideoCodec codec() const override { return codec_; }
  SubmitResult submit(const VideoPacket& packet) override {
    kernel::ScopedMutex guard(s_->lock);
    if (!s_->dec && !core_->open(*s_)) [[unlikely]] {
      ++s_->earlier.errors;
      return SubmitResult::Invalid;
    }
    return s_->dec->submit(packet);
  }
  bool receive(VideoFrame* frame) override {
    kernel::ScopedMutex guard(s_->lock);
    if (!s_->dec) return false;
    if (!s_->engine_backed) return s_->dec->receive(frame);
    VideoFrame picture;
    if (!s_->dec->receive(&picture)) return false;
    if (!copy_frame(picture, s_->out, frame)) [[unlikely]] {
      ++s_->earlier.errors;
      return false;
    }
    return true;
  }
  void flush() override {
    kernel::ScopedMutex guard(s_->lock);
    if (s_->dec) s_->dec->flush();
  }
  void reset() override {
    kernel::ScopedMutex guard(s_->lock);
    if (s_->dec) s_->dec->reset();
  }
  VideoFormat output_format() const override {
    kernel::ScopedMutex guard(s_->lock);
    return s_->dec ? s_->dec->output_format() : VideoFormat();
  }
  VideoCodecStatistics statistics() const override {
    kernel::ScopedMutex guard(s_->lock);
    VideoCodecStatistics total = s_->earlier;
    if (s_->dec) add(total, s_->dec->statistics());
    return total;
  }

 private:
  SharedPointer<Core> core_;
  Session* s_;
  VideoCodec codec_;
};

class SessionEncoder final : public IVideoEncoder {
 public:
  SessionEncoder(SharedPointer<Core> core, Session* session) : core_(util::move(core)), s_(session), codec_(session->encode.codec) {}
  ~SessionEncoder() { core_->close(s_); }
  SessionEncoder(const SessionEncoder&) = delete;
  SessionEncoder& operator=(const SessionEncoder&) = delete;

  VideoCodec codec() const override { return codec_; }
  SubmitResult submit(const VideoFrame& frame) override {
    kernel::ScopedMutex guard(s_->lock);
    if (!s_->enc && !core_->open(*s_)) [[unlikely]] {
      ++s_->earlier.errors;
      return SubmitResult::Invalid;
    }
    return s_->enc->submit(frame);
  }
  bool receive(VideoPacket* packet) override {
    kernel::ScopedMutex guard(s_->lock);
    if (!s_->enc) return false;
    if (!s_->engine_backed) return s_->enc->receive(packet);
    VideoPacket p;
    if (!s_->enc->receive(&p)) return false;
    if (!copy_packet(p, s_->out, packet)) [[unlikely]] {
      ++s_->earlier.errors;
      return false;
    }
    return true;
  }
  void flush() override {
    kernel::ScopedMutex guard(s_->lock);
    if (s_->enc) s_->enc->flush();
  }
  VideoCodecStatistics statistics() const override {
    kernel::ScopedMutex guard(s_->lock);
    VideoCodecStatistics total = s_->earlier;
    if (s_->enc) add(total, s_->enc->statistics());
    return total;
  }

 private:
  SharedPointer<Core> core_;
  Session* s_;
  VideoCodec codec_;
};

}  // namespace

// The real session, made under the gate: by the device (its engine where the codec passed its test) while the engine path is up, else
// by its CPU base. Only a codec the engine runs makes the session engine-backed (the one video_down() ends).
bool Core::open(Session& s) {
  kernel::ScopedMutex guard(gate);
  const VideoCodecInfo& now = device.info();
  if (s.decoder) {
    DecoderConfig c = s.decode;
    c.codec_config = s.codec_config.view();
    const bool on_engine = engine && engine_decoders == 0 &&
                           (__atomic_load_n(&now.accelerated_decode_codecs, __ATOMIC_ACQUIRE) & codec_mask(c.codec)) != 0;
    s.dec = on_engine ? device.create_decoder(c) : device.SoftwareVideoCodec::create_decoder(c);
    s.engine_backed = on_engine && static_cast<bool>(s.dec);
    engine_decoders += s.engine_backed;
    return static_cast<bool>(s.dec);
  }
  const bool on_engine = engine && engine_encoders == 0 &&
                         (__atomic_load_n(&now.accelerated_encode_codecs, __ATOMIC_ACQUIRE) & codec_mask(s.encode.codec)) != 0;
  s.enc = on_engine ? device.create_encoder(s.encode) : device.SoftwareVideoCodec::create_encoder(s.encode);
  s.engine_backed = on_engine && static_cast<bool>(s.enc);
  engine_encoders += s.engine_backed;
  return static_cast<bool>(s.enc);
}

// s.lock held: the real session goes (its destroy message reaches the engine first) and the gate's count with it.
void Core::drop(Session& s) {
  s.dec.reset();
  s.enc.reset();
  if (!s.engine_backed) return;
  s.engine_backed = false;
  kernel::ScopedMutex guard(gate);
  if (s.decoder) --engine_decoders;
  else --engine_encoders;
}

void Core::close(Session* s) {
  kernel::ScopedMutex guard(registry);
  {
    kernel::ScopedMutex hold(s->lock);
    drop(*s);
  }
  (void)sessions.erase(s);
  __atomic_fetch_sub(&live, 1, __ATOMIC_RELAXED);
}

// --- the device ----------------------------------------------------------------------------------------------------------------------------------

AmdNavi4xVideoCodec::AmdNavi4xVideoCodec(allocators::IAllocator& allocator, driver::ITimeSource& time, const VideoCodecFacts& facts)
    : allocator_(allocator), facts_(facts), core_(SharedPointer<Core>::make(allocator, allocator, time)) {}

AmdNavi4xVideoCodec::~AmdNavi4xVideoCodec() {
  if (!core_) return;
  kernel::ScopedMutex guard(core_->transition);
  down_locked(*core_);
}

const VideoCodecInfo& AmdNavi4xVideoCodec::info() const {
  static constexpr VideoCodecInfo kNone{};
  return core_ ? core_->device.info() : kNone;
}

const char* AmdNavi4xVideoCodec::engine_summary() const { return core_ ? core_->device.engine_summary() : ""; }

bool AmdNavi4xVideoCodec::gpu_location(PciAddress* out) const {
  if (!facts_.has_gpu || out == nullptr) return false;
  *out = facts_.gpu;
  return true;
}

UniquePointer<IVideoDecoder> AmdNavi4xVideoCodec::create_decoder(const DecoderConfig& config) {
  if (!core_) [[unlikely]] return UniquePointer<IVideoDecoder>();
  Core& core = *core_;
  Session* s = nullptr;
  {
    kernel::ScopedMutex guard(core.registry);
    s = core.sessions.emplace(core.allocator);
  }
  if (s == nullptr) [[unlikely]] return UniquePointer<IVideoDecoder>();
  __atomic_fetch_add(&core.live, 1, __ATOMIC_RELAXED);
  bool ok = false;
  {
    kernel::ScopedMutex guard(s->lock);
    s->decoder = true;
    s->decode = config;
    ok = s->codec_config.append(config.codec_config) && core.open(*s);
  }
  UniquePointer<IVideoDecoder> session;
  if (ok) session = UniquePointer<IVideoDecoder>::make_as<SessionDecoder>(allocator_, core_, s);
  if (!session) [[unlikely]] core.close(s);
  return session;
}

UniquePointer<IVideoEncoder> AmdNavi4xVideoCodec::create_encoder(const EncoderConfig& config) {
  if (!core_) [[unlikely]] return UniquePointer<IVideoEncoder>();
  Core& core = *core_;
  Session* s = nullptr;
  {
    kernel::ScopedMutex guard(core.registry);
    s = core.sessions.emplace(core.allocator);
  }
  if (s == nullptr) [[unlikely]] return UniquePointer<IVideoEncoder>();
  __atomic_fetch_add(&core.live, 1, __ATOMIC_RELAXED);
  bool ok = false;
  {
    kernel::ScopedMutex guard(s->lock);
    s->decoder = false;
    s->encode = config;
    ok = core.open(*s);
  }
  UniquePointer<IVideoEncoder> session;
  if (ok) session = UniquePointer<IVideoEncoder>::make_as<SessionEncoder>(allocator_, core_, s);
  if (!session) [[unlikely]] core.close(s);
  return session;
}

void AmdNavi4xVideoCodec::video_up(AmdNavi4xVideo& video, IAmdNavi4xVideoWork& work) {
  if (!core_) [[unlikely]] return;
  Core& core = *core_;
  kernel::ScopedMutex guard(core.transition);
  down_locked(core);
  core.work = &work;
  const uint32_t index = video.codec_instance();
  av::AmdVideoRing* ring = index < kMaxVcnInstances ? video.unified_ring(index) : nullptr;
  if (ring == nullptr) [[unlikely]] {
    core.state = VideoCodecState::kNoInstance;
    return;
  }
  core.instance = index;
  if (!work.allocate_video_work(kDecodeWorkBytes, &core.decode_memory)) [[unlikely]] {
    core.state = VideoCodecState::kNoMemory;
    return;
  }
  av::AmdVideoCodecDeviceConfig decode;
  decode.vcn = video.vcn_version();
  decode.instance = index;
  decode.codec_disable_mask = video.codec_disable(index);
  decode.ring = ring;
  decode.signature = true;   // VCN 5.0: unified IBs carry the signature packet (as the IB test of the bring-up)
  decode.mapper = core.decode_memory.mapper;
  decode.work_gpu = core.decode_memory.gpu;
  decode.work_physical = core.decode_memory.physical;
  decode.work_bytes = core.decode_memory.bytes;

  av::AmdVideoVcnEncodeConfig encode;
  const bool encode_memory = work.allocate_video_work(kEncodeWorkBytes, &core.encode_memory);
  if (encode_memory) {
    encode.vcn = decode.vcn;
    encode.instance = index;
    encode.codec_disable_mask = decode.codec_disable_mask;
    encode.ring = ring;
    encode.signature = true;
    const Optional<uint32_t> version = av::encoder_interface_version(decode.vcn, av::decode_vcn_version(video.firmware_version()));
    encode.interface_version = version.has_value() ? version.value() : 0;
    encode.mapper = core.encode_memory.mapper;
    encode.work_gpu = core.encode_memory.gpu;
    encode.work_physical = core.encode_memory.physical;
    encode.work_bytes = core.encode_memory.bytes;
    // av1_default_cdf stays empty: no document gives the firmware's default CDF table, so AV1 encoding stays on the CPU (status file).
  }
  kernel::ScopedMutex hold_gate(core.gate);
  core.decode = core.device.enable_decode(decode);
  core.encode = encode_memory ? core.device.enable_encode(encode) : av::EncodeEnable::NoMemory;
  core.engine = core.decode == av::DecodeEnable::Enabled || core.encode == av::EncodeEnable::Enabled;
  core.state = VideoCodecState::kUp;
}

void AmdNavi4xVideoCodec::video_down() {
  if (!core_) [[unlikely]] return;
  kernel::ScopedMutex guard(core_->transition);
  down_locked(*core_);
}

// transition held. New real sessions go to the CPU first; then every engine-backed one is ended (a call in progress on it finishes
// first); then the engine path is given up and its memory goes back.
void AmdNavi4xVideoCodec::down_locked(Core& core) {
  if (core.state == VideoCodecState::kDown) return;
  {
    kernel::ScopedMutex hold_gate(core.gate);
    core.engine = false;
  }
  {
    kernel::ScopedMutex guard(core.registry);
    for (Session& s : core.sessions) {
      kernel::ScopedMutex hold(s.lock);
      if (!s.engine_backed) continue;
      if (s.dec) add(s.earlier, s.dec->statistics());
      if (s.enc) add(s.earlier, s.enc->statistics());
      core.drop(s);
      __atomic_fetch_add(&core.ended, 1, __ATOMIC_RELAXED);
    }
  }
  if (core.state == VideoCodecState::kUp) {
    kernel::ScopedMutex hold_gate(core.gate);
    core.device.shutdown();
  }
  if (core.work != nullptr) {
    core.work->release_video_work(core.decode_memory);
    core.work->release_video_work(core.encode_memory);
  }
  core.decode_memory = VideoWorkMemory();
  core.encode_memory = VideoWorkMemory();
  core.work = nullptr;
  core.instance = kMaxVcnInstances;
  core.decode = av::DecodeEnable::BadConfig;
  core.encode = av::EncodeEnable::BadConfig;
  core.state = VideoCodecState::kDown;
}

VideoCodecState AmdNavi4xVideoCodec::state() const {
  kernel::ScopedMutex guard(core_->transition);
  return core_->state;
}

av::DecodeEnable AmdNavi4xVideoCodec::decode_result() const {
  kernel::ScopedMutex guard(core_->transition);
  return core_->decode;
}

av::EncodeEnable AmdNavi4xVideoCodec::encode_result() const {
  kernel::ScopedMutex guard(core_->transition);
  return core_->encode;
}

uint32_t AmdNavi4xVideoCodec::instance() const {
  kernel::ScopedMutex guard(core_->transition);
  return core_->instance;
}

uint64_t AmdNavi4xVideoCodec::sessions() const { return __atomic_load_n(&core_->live, __ATOMIC_RELAXED); }
uint64_t AmdNavi4xVideoCodec::ended_sessions() const { return __atomic_load_n(&core_->ended, __ATOMIC_RELAXED); }
const av::AmdVideoCodecDevice& AmdNavi4xVideoCodec::device() const { return core_->device; }

UniquePointer<IAmdNavi4xVideoClient> create_amd_navi4x_video_codec(allocators::IAllocator& allocator, driver::ITimeSource& time,
                                                                   const VideoCodecFacts& facts) {
  return UniquePointer<IAmdNavi4xVideoClient>::make_as<AmdNavi4xVideoCodec>(allocator, allocator, time, facts);
}

}  // namespace hardware::amd_navi4x
