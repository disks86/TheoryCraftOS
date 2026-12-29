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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMpeg2.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVc1.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"
#include "Utility/Move.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = IntelSklGt::kPage;
// Media companion 5: the registers stored after every picture, in this order (one MI_STORE_REGISTER_MEM each).
constexpr uint32_t kStatusRegisters[] = {kMfxErrorFlag, kMfxFrameCrc, kMfxMbCount};
constexpr uint64_t kStatusCount = sizeof(kStatusRegisters) / sizeof(kStatusRegisters[0]);
// The closing flush, the stores and the batch end with its padding.
constexpr uint64_t kTrailerDwords = packet::MiFlushDw::kDwords + kStatusCount * packet::MiStoreRegisterMem::kDwords + 2;

constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

}  // namespace

// ---------------------------------------------------------------- SklVideoSession

SklVideoSession::SklVideoSession(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared)
    : allocator_(allocator), shared_(shared) {}

bool SklVideoSession::attach(ISklVideoSessionOwner& owner) {
  if (owner_ != nullptr || !shared_) [[unlikely]] return false;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ == SklVideoShared::State::Closed) [[unlikely]] return false;
  // 13: MFX work may go to either VDBox of a GT3 or GT4; the one with fewer sessions takes the new one (VCS0 on a tie).
  const uint32_t index = s.engines_[1].present && s.engines_[1].sessions < s.engines_[0].sessions ? 1u : 0u;
  if (!s.engines_[index].present) [[unlikely]] return false;
  if (!s.sessions_.push_back(this)) [[unlikely]] return false;
  ++s.engines_[index].sessions;
  engine_ = index == 1 ? Engine::Vcs1 : Engine::Vcs0;
  owner_ = &owner;
  released_ = false;
  return true;
}

void SklVideoSession::detach() {
  if (owner_ == nullptr) return;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  for (uint64_t i = 0; i < s.sessions_.count(); ++i) {
    if (s.sessions_[i] != this) continue;
    (void)s.sessions_.remove_at(i);
    --s.engines_[engine_index()].sessions;
    break;
  }
  release_all();
  owner_ = nullptr;
}

void SklVideoSession::release_all() {
  kernel::ScopedMutex engine(shared_->engine_lock(engine_index()));
  if (released_) return;
  release();
}

void SklVideoSession::release() {
  // The context first: destroy() waits for it to leave the engine, so the GPU is done with the owner's memory and the buffers below when
  // they go.
  if (context_) context_->destroy();
  context_ = UniquePointer<IntelSklClientContext>();
  owner_->release_engine();
  bitstream_.release();
  batch_.release();
  status_.release();
  pending_ = false;
  released_ = true;
}

MemStatus SklVideoSession::quiescent() {
  if (!pending_ || !context_) return MemStatus::Ok;
  const MemStatus st = context_->wait(last_sequence_, 0);
  if (st == MemStatus::Timeout) return MemStatus::Busy;   // still on the engine
  pending_ = false;   // done, or ended by a reset (Invalid): either way the GPU no longer touches the memory
  return MemStatus::Ok;
}

MemStatus SklVideoSession::ensure_buffer(IntelSklGt& gt, IntelSklClientBuffer& buffer, uint64_t bytes) {
  if (bytes == 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  if (buffer.valid() && buffer.bytes() >= bytes) return MemStatus::Ok;
  buffer.release();
  return buffer.allocate(gt, round_page(bytes));
}

MemStatus SklVideoSession::upload_bitstream(IntelSklGt& gt, ArrayView<const ConstByteView> pieces, uint64_t* bytes) {
  uint64_t total = 0;
  for (const ConstByteView& piece : pieces) {
    if (piece.size() > kMaxBitstreamBytes - total) [[unlikely]] return MemStatus::BadArgument;
    total += piece.size();
  }
  if (total == 0) [[unlikely]] return MemStatus::BadArgument;
  // Grown in 64 KiB steps, so a stream of similar pictures does not reallocate every time.
  const uint64_t wanted = (total + kBitstreamPadding + 0xFFFF) & ~uint64_t{0xFFFF};
  MemStatus st = MemStatus::Ok;
  if (!bitstream_.valid() || bitstream_.bytes() < total + kBitstreamPadding) st = ensure_buffer(gt, bitstream_, wanted);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const ByteView out = bitstream_.view();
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

MemStatus SklVideoSession::begin_batch(IntelSklGt& gt, uint64_t dwords, ArrayView<uint32_t>* space) {
  if (dwords == 0 || dwords > kMaxBatchDwords) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = ensure_buffer(gt, batch_, (dwords + kTrailerDwords) * 4);
  if (st == MemStatus::Ok) st = ensure_buffer(gt, status_, kPage);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *space = batch_.dwords().first(dwords);
  return MemStatus::Ok;
}

MemStatus SklVideoSession::run(IntelSklGt& gt, uint64_t dwords, SklDecodeStatus* status) {
  if (!batch_.valid() || !status_.valid() || dwords == 0 || dwords + kTrailerDwords > batch_.dwords().size()) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (!context_) {
    context_ = UniquePointer<IntelSklClientContext>::make(allocator_, gt, engine_);
    if (!context_) [[unlikely]] return MemStatus::OutOfMemory;
  }
  if (!context_->created()) {
    const MemStatus st = context_->create();
    if (st != MemStatus::Ok) [[unlikely]] {
      context_ = UniquePointer<IntelSklClientContext>();
      return st;
    }
  }
  // Media 2: the job ends with MI_FLUSH_DW (with the video pipeline cache invalidate, 13); Media 5: then the status registers, which
  // the flush has made final, into the status page (PPGTT: the batch runs in the kernel address space, where the buffer has the same
  // address).
  const ArrayView<uint32_t> space = batch_.dwords();
  intel_mem::IntelMemCommandWriter w(space.subview(dwords, space.size() - dwords));
  PacketBuilder b(w);
  b.begin<packet::MiFlushDw>();
  b.set(packet::MiFlushDw::kVideoPipelineCacheInvalidate, 1);
  status_.view().fill(0);
  for (uint64_t i = 0; i < kStatusCount; ++i) {
    b.begin<packet::MiStoreRegisterMem>();
    b.set_address(packet::MiStoreRegisterMem::kRegisterAddress, vdbox_register(engine_, kStatusRegisters[i]));
    b.set_address(packet::MiStoreRegisterMem::kMemoryAddress, status_.address() + i * 4);
  }
  if (!b.ok()) [[unlikely]] return b.status();
  if (!w.emit(intel_mem::cmd::kMiBatchBufferEnd) || !w.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  status_.clean();
  batch_.clean();
  uint32_t sequence = 0;
  MemStatus st = context_->submit(batch_.address(), &sequence);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  last_sequence_ = sequence;
  pending_ = true;
  ++runs_;
  st = context_->wait(sequence, kPictureTimeoutUs);
  if (st == MemStatus::Timeout) [[unlikely]] return st;   // pending_ stays: the memory is the engine's until it ends
  pending_ = false;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  status_.invalidate();
  const ArrayView<const uint32_t> stored = status_.dwords();
  status->error_flags = __atomic_load_n(&stored[0], __ATOMIC_ACQUIRE);
  status->frame_crc = __atomic_load_n(&stored[1], __ATOMIC_ACQUIRE);
  status->mb_count = __atomic_load_n(&stored[2], __ATOMIC_ACQUIRE);
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- SklVideoLease

SklVideoLease::SklVideoLease(SklVideoShared& shared, SklVideoSession& session) : shared_(shared), index_(session.engine_index()) {
  shared_.engine_lock(index_).lock();
  if (shared_.open() && session.attached() && !session.released()) gt_ = shared_.gt();
}

// ---------------------------------------------------------------- IntelSklVideoDevice

bool IntelSklVideoDevice::initialize() {
  if (open()) return true;
  const bool vcs0 = (gt_.engines() & engine_bit(Engine::Vcs0)) != 0;
  const bool vcs1 = (gt_.engines() & engine_bit(Engine::Vcs1)) != 0;
  if (!gt_.accepting() || !vcs0) [[unlikely]] return false;
  if (!shared_) {
    shared_ = SharedPointer<SklVideoShared>::make(allocator_, allocator_);
    if (!shared_) [[unlikely]] return false;
  }
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (!s.sessions_.reserve(kExpectedSessions)) [[unlikely]] return false;   // (the registry grows past it when needed)
  s.engines_[0].present = true;
  s.engines_[1].present = vcs1;
  __atomic_store_n(&s.gt_, &gt_, __ATOMIC_RELEASE);
  __atomic_store_n(&s.state_, SklVideoShared::State::Open, __ATOMIC_RELEASE);
  info_ = VideoCodecInfo{};
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1);
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.max_width = kMaxWidthMbs * 16;
  info_.max_height = kMaxHeightMbs * 16;
  summary_ = vcs1 ? "Gen9 MFX on VCS0 and VCS1: MPEG-2 and VC-1 decode" : "Gen9 MFX on VCS0: MPEG-2 and VC-1 decode";
  return true;
}

void IntelSklVideoDevice::shutdown() {
  if (!shared_) return;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ == SklVideoShared::State::Closed) return;
  __atomic_store_n(&s.state_, SklVideoShared::State::Closed, __ATOMIC_RELEASE);
  // Every session's memory back while the GT is still there; each waits for its engine's picture in progress.
  for (SklVideoSession* session : s.sessions_) session->release_all();
  __atomic_store_n(&s.gt_, static_cast<IntelSklGt*>(nullptr), __ATOMIC_RELEASE);
  info_ = VideoCodecInfo{};
  summary_ = "";
}

void IntelSklVideoDevice::suspend() {
  if (!shared_) return;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ != SklVideoShared::State::Open) return;
  __atomic_store_n(&s.state_, SklVideoShared::State::Suspended, __ATOMIC_RELEASE);
  // A picture already on an engine finishes before the GT is suspended: take and drop each engine lock.
  for (uint32_t i = 0; i < SklVideoShared::kEngines; ++i) {
    s.engine_lock(i).lock();
    s.engine_lock(i).unlock();
  }
}

void IntelSklVideoDevice::resume() {
  if (!shared_) return;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  if (s.state_ == SklVideoShared::State::Suspended) __atomic_store_n(&s.state_, SklVideoShared::State::Open, __ATOMIC_RELEASE);
}

uint32_t IntelSklVideoDevice::live_sessions() const {
  if (!shared_) return 0;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  return static_cast<uint32_t>(s.sessions_.count());
}

uint32_t IntelSklVideoDevice::sessions_on(Engine engine) const {
  if (!shared_ || (engine != Engine::Vcs0 && engine != Engine::Vcs1)) return 0;
  SklVideoShared& s = *shared_;
  kernel::ScopedMutex lock(s.mutex_);
  return s.engines_[engine == Engine::Vcs1 ? 1 : 0].sessions;
}

UniquePointer<IVideoDecoder> IntelSklVideoDevice::create_decoder(const DecoderConfig& config) {
  if (!open() || !can_decode(config.codec)) return UniquePointer<IVideoDecoder>();
  if (config.width > info_.max_width || config.height > info_.max_height) return UniquePointer<IVideoDecoder>();
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<IntelSklVc1Decoder> session = UniquePointer<IntelSklVc1Decoder>::make(allocator_, allocator_, shared_, config);
    if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(util::move(session));
  }
  UniquePointer<IntelSklMpeg2Decoder> session = UniquePointer<IntelSklMpeg2Decoder>::make(allocator_, allocator_, shared_, config);
  if (!session || !session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();
  return UniquePointer<IVideoDecoder>(util::move(session));
}

// No encoder session is written yet (status file K2): info() announces no encode codec, so every configuration is one this device does
// not serve.
UniquePointer<IVideoEncoder> IntelSklVideoDevice::create_encoder(const EncoderConfig& config) {
  (void)config;
  return UniquePointer<IVideoEncoder>();
}

}  // namespace hardware::intel_skl
