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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8JpegDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vp8Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mpeg2Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vc1Decoder.hpp"

namespace hardware::intel_gen8 {

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint64_t kStatusStoreDwords = 4 * 8;   // MI_STORE_REGISTER_MEM per register of the largest set this file stores
constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
}  // namespace

// ---------------------------------------------------------------- Gen8VideoEngineSession

Gen8VideoEngineSession::Gen8VideoEngineSession(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared)
    : allocator_(allocator), shared_(shared) {}

Gen8VideoEngineSession::~Gen8VideoEngineSession() { detach(); }

bool Gen8VideoEngineSession::attach(IGen8VideoSession& owner) {
  if (owner_ != nullptr || !shared_) [[unlikely]] return false;
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ == Gen8VideoShared::State::Closed) [[unlikely]] return false;
  // 13: work may go to either video engine of a GT3; the one with fewer sessions takes the new one (VCS0 on a tie).
  uint32_t index = 0;
  if (s.engines_[1].present && s.engines_[1].sessions < s.engines_[0].sessions) index = 1;
  if (!s.engines_[index].present) [[unlikely]] return false;
  if (!s.sessions_.push_back(this)) [[unlikely]] return false;
  ++s.engines_[index].sessions;
  engine_ = index == 1 ? Gen8Engine::Vcs1 : Gen8Engine::Vcs0;
  owner_ = &owner;
  released_ = false;
  return true;
}

void Gen8VideoEngineSession::detach() {
  if (owner_ == nullptr) return;
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  for (uint64_t i = 0; i < s.sessions_.count(); ++i) {
    if (s.sessions_[i] != this) continue;
    (void)s.sessions_.remove_at(i);
    --s.engines_[engine_index()].sessions;
    break;
  }
  release_all(s.gt_);
  owner_ = nullptr;
}

void Gen8VideoEngineSession::release_all(IntelGen8Gt* gt) {
  kernel::ScopedMutex engine(shared_->engine_lock(engine_index()));
  if (released_) return;
  owner_->release_engine();
  release(gt);
}

void Gen8VideoEngineSession::release(IntelGen8Gt* gt) {
  if (context_ && gt) gt->destroy_context(context_);   // drains (or resets) the engine before the image and ring go
  context_ = UniquePointer<IntelGen8Context>();
  bitstream_.release();
  batch_.release();
  status_.release();
  released_ = true;
}

MemStatus Gen8VideoEngineSession::ensure_context(IntelGen8Gt& gt) {
  if (context_) return MemStatus::Ok;
  if (!gt.running()) [[unlikely]] return MemStatus::NotReady;
  context_ = gt.create_context(engine_);
  if (!context_) [[unlikely]] return MemStatus::OutOfMemory;
  return MemStatus::Ok;
}

MemStatus Gen8VideoEngineSession::ensure_buffer(IntelGen8Gt& gt, Gen8GgttBuffer& buffer, uint64_t bytes) {
  if (bytes == 0 || bytes > (1ull << 32)) [[unlikely]] return MemStatus::BadArgument;
  if (buffer.valid() && buffer.bytes() >= bytes) return MemStatus::Ok;
  buffer.release();
  return buffer.allocate(allocator_, gt.ggtt(), round_page(bytes), CacheLevel::Cached);
}

MemStatus Gen8VideoEngineSession::upload_bitstream(IntelGen8Gt& gt, ArrayView<const ConstByteView> pieces, uint64_t* bytes) {
  uint64_t total = 0;
  for (const ConstByteView& piece : pieces) {
    if (piece.size() > (1ull << 29) - total) [[unlikely]] return MemStatus::BadArgument;   // the BSD objects' offsets are 29 bits
    total += piece.size();
  }
  if (total == 0) [[unlikely]] return MemStatus::BadArgument;
  // Grown in 64 KiB steps so that a stream of similar pictures does not reallocate every time.
  const uint64_t wanted = (total + kBitstreamPadding + 0xFFFF) & ~uint64_t{0xFFFF};
  MemStatus s = ensure_buffer(gt, bitstream_, total + kBitstreamPadding);
  if (s == MemStatus::Ok && bitstream_.bytes() < wanted) s = ensure_buffer(gt, bitstream_, wanted);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  ByteView out = bitstream_.view();
  uint64_t at = 0;
  for (const ConstByteView& piece : pieces) {
    out.subview(at, piece.size()).copy_from(piece);
    at += piece.size();
  }
  out.subview(at, kBitstreamPadding).fill(0);
  bitstream_.clean();
  *bytes = total;
  return MemStatus::Ok;
}

MemStatus Gen8VideoEngineSession::begin_batch(IntelGen8Gt& gt, uint64_t dwords, intel_mem::IntelMemCommandWriter* writer) {
  if (dwords > (1ull << 24)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t total = dwords + kStatusStoreDwords + 2;
  MemStatus s = ensure_buffer(gt, batch_, total * 4);
  if (s == MemStatus::Ok) s = ensure_buffer(gt, status_, kPage);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  *writer = intel_mem::IntelMemCommandWriter(batch_.dwords());
  return MemStatus::Ok;
}

MemStatus Gen8VideoEngineSession::run(IntelGen8Gt& gt, intel_mem::IntelMemCommandWriter& w, Gen8VideoStatusSet set, Gen8VideoStatusBlock* status) {
  if (!batch_.valid() || !status_.valid() || !w.ok()) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = ensure_context(gt);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // 13.5: the status registers stored at the end of the picture, into a page the CPU reads back.
  status_.view().fill(0);
  status_.clean();
  s = emit_video_status(w, engine_, set, status_.ggtt(), true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!w.emit(cmd::kMiBatchBufferEnd) || !w.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  batch_.clean();
  Gen8Fence fence;
  s = gt.submit(*context_, Gen8Submission{batch_.ggtt(), false}, &fence);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  ++runs_;
  s = gt.wait(engine_, fence, kPictureTimeoutUs);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  status_.invalidate();
  if (!status->parse(set, status_.dwords())) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- Gen8VideoEngineLease

Gen8VideoEngineLease::Gen8VideoEngineLease(Gen8VideoShared& shared, Gen8VideoEngineSession& session)
    : shared_(shared), index_(session.engine_index()) {
  shared_.engine_lock(index_).lock();
  if (shared_.open() && session.attached() && !session.released()) gt_ = shared_.gt();
}

// ---------------------------------------------------------------- IntelGen8VideoDevice

IntelGen8VideoDevice::IntelGen8VideoDevice(allocators::IAllocator& allocator, IntelGen8Gt& gt) : allocator_(allocator), gt_(gt) {}

bool IntelGen8VideoDevice::initialize() {
  if (open()) return true;
  const bool vcs0 = (gt_.engines() & engine_bit(Gen8Engine::Vcs0)) != 0;
  const bool vcs1 = (gt_.engines() & engine_bit(Gen8Engine::Vcs1)) != 0;
  if (!gt_.running() || !vcs0) [[unlikely]] return false;
  if (!shared_) {
    shared_ = SharedPointer<Gen8VideoShared>::make(allocator_, allocator_);
    if (!shared_) [[unlikely]] return false;
  }
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  // Room for the usual number of sessions up front (the registry grows past it when needed).
  if (!s.sessions_.reserve(kExpectedSessions)) [[unlikely]] return false;
  s.engines_[0].present = true;
  s.engines_[1].present = vcs1;
  __atomic_store_n(&s.gt_, &gt_, __ATOMIC_RELEASE);
  __atomic_store_n(&s.state_, Gen8VideoShared::State::Open, __ATOMIC_RELEASE);
  info_ = VideoCodecInfo{};
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Vc1) | codec_mask(VideoCodec::Mjpeg) |
                        codec_mask(VideoCodec::Vp8);
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.encode_codecs = codec_mask(VideoCodec::H264);
  info_.accelerated_encode_codecs = info_.encode_codecs;
  info_.max_width = kMaxWidthMbs * 16;
  info_.max_height = kMaxHeightMbs * 16;
  summary_ = vcs1 ? "Gen8 MFX on VCS0 and VCS1: MPEG-2, H.264, VC-1, JPEG and VP8 decode, H.264 encode"
                  : "Gen8 MFX on VCS0: MPEG-2, H.264, VC-1, JPEG and VP8 decode, H.264 encode";
  return true;
}

void IntelGen8VideoDevice::shutdown() {
  if (!shared_) return;
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ == Gen8VideoShared::State::Closed) return;
  __atomic_store_n(&s.state_, Gen8VideoShared::State::Closed, __ATOMIC_RELEASE);
  // Every session's memory back while the GT is still there; each waits for its engine's picture in progress.
  for (Gen8VideoEngineSession* session : s.sessions_) session->release_all(s.gt_);
  __atomic_store_n(&s.gt_, static_cast<IntelGen8Gt*>(nullptr), __ATOMIC_RELEASE);
  info_ = VideoCodecInfo{};
  summary_ = "";
}

void IntelGen8VideoDevice::suspend() {
  if (!shared_) return;
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ != Gen8VideoShared::State::Open) return;
  __atomic_store_n(&s.state_, Gen8VideoShared::State::Suspended, __ATOMIC_RELEASE);
  // A picture already on an engine finishes before the GT is suspended: take and drop each engine lock.
  for (uint32_t i = 0; i < Gen8VideoShared::kEngines; ++i) {
    s.engine_lock(i).lock();
    s.engine_lock(i).unlock();
  }
}

void IntelGen8VideoDevice::resume() {
  if (!shared_) return;
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ == Gen8VideoShared::State::Suspended) __atomic_store_n(&s.state_, Gen8VideoShared::State::Open, __ATOMIC_RELEASE);
}

uint32_t IntelGen8VideoDevice::live_sessions() const {
  if (!shared_) return 0;
  Gen8VideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  return static_cast<uint32_t>(s.sessions_.count());
}

UniquePointer<IVideoDecoder> IntelGen8VideoDevice::create_decoder(const DecoderConfig& config) {
  if (!open() || !can_decode(config.codec)) return UniquePointer<IVideoDecoder>();
  if (config.width > info_.max_width || config.height > info_.max_height) return UniquePointer<IVideoDecoder>();
  if (config.codec == VideoCodec::Mpeg2) {
    if (config.width > kMaxMpeg2WidthMbs * 16) return UniquePointer<IVideoDecoder>();
    UniquePointer<IntelGen8Mpeg2Decoder> session = UniquePointer<IntelGen8Mpeg2Decoder>::make(allocator_, allocator_, shared_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::Mjpeg) {
    UniquePointer<IntelGen8JpegDecoder> session = UniquePointer<IntelGen8JpegDecoder>::make(allocator_, allocator_, shared_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::Vp8) {
    UniquePointer<IntelGen8Vp8Decoder> session = UniquePointer<IntelGen8Vp8Decoder>::make(allocator_, allocator_, shared_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<IntelGen8Vc1Decoder> session = UniquePointer<IntelGen8Vc1Decoder>::make(allocator_, allocator_, shared_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  UniquePointer<IntelGen8AvcDecoder> session = UniquePointer<IntelGen8AvcDecoder>::make(allocator_, allocator_, shared_, config);
  if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
  return UniquePointer<IVideoDecoder>(util::move(session));
}

// H.264 only (IntelGen8AvcEncoder, 13.4); the PAK's JPEG and Cherryview's VP8 encode have no session (status file).
UniquePointer<IVideoEncoder> IntelGen8VideoDevice::create_encoder(const EncoderConfig& config) {
  if (!open() || config.codec != VideoCodec::H264) return UniquePointer<IVideoEncoder>();
  if (config.width > info_.max_width || config.height > info_.max_height) return UniquePointer<IVideoEncoder>();
  UniquePointer<IntelGen8AvcEncoder> session = UniquePointer<IntelGen8AvcEncoder>::make(allocator_, allocator_, shared_, config);
  if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoEncoder>();
  return UniquePointer<IVideoEncoder>(util::move(session));
}

UniquePointer<IIntelGen8VideoPart> gen8_make_video(allocators::IAllocator& allocator, IntelGen8Gt& gt) {
  return UniquePointer<IIntelGen8VideoPart>::make_as<IntelGen8VideoDevice>(allocator, allocator, gt);
}

}  // namespace hardware::intel_gen8
