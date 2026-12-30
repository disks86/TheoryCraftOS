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

// The video codec engines of a Gen8 GT as an IVideoCodecDevice (docs/Hardware/Intel/Gen8Broadwell.md 13, 13.1, 13.5; contract 4.5).
//
//  - IntelGen8VideoDevice: what the instance offers through video_codec(). It serves the codecs whose sessions are written (MPEG-2
//    decode, IntelGen8Mpeg2Decoder; H.264 decode, IntelGen8AvcDecoder; VC-1 decode, IntelGen8Vc1Decoder;
//    JPEG (MJPEG) decode, IntelGen8JpegDecoder; VP8 decode, IntelGen8Vp8Decoder; H.264 encode, IntelGen8AvcEncoder) and announces only
//    those; create_decoder() and create_encoder() for anything else return an empty pointer (the device does not serve them: info()
//    says so).
//  - Gen8VideoShared: the state the device and its sessions share, kept alive by every session (SharedPointer) so that a session
//    the caller still holds after the device was shut down only finds the engine gone. It holds the GT pointer, the closed and
//    suspended flags, one lock per video engine (a picture is one batch that cannot be preempted, 13.1 rule 2, so a picture holds its
//    engine's lock from the batch build to the read-back) and the registry of live sessions (to release their engine memory before the
//    GT goes away).
//  - Gen8VideoEngineSession: the engine half of one session: a context of its own on VCS0 or VCS1 (Broadwell GT3 has two identical
//    engines, 13: a session goes to the one with fewer sessions), GGTT buffers that grow on demand, the bitstream upload, and run():
//    the picture's commands, then the decode status set of 13.5 stored by MI_STORE_REGISTER_MEM, MI_BATCH_BUFFER_END, submitted as a
//    privileged GGTT batch (every address in it is a GGTT address, 9.1) through IntelGen8Gt::submit, waited for, and the status block
//    read back.
//
// Lock order: Gen8VideoShared::mutex (registry, flags) before an engine lock. Session code that touches GPU memory holds its engine's
// lock (Gen8VideoEngineLease) and checks there that the device is open and the session's memory is still there.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoPart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoStatus.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

// The decoder or encoder that owns a Gen8VideoEngineSession: release_engine() frees its own GPU memory (surfaces, scratch), called with
// the session's engine lock held when the device shuts down or the session detaches.
class IGen8VideoSession {
 public:
  virtual void release_engine() = 0;

 protected:
  ~IGen8VideoSession() = default;
};

class Gen8VideoEngineSession;

class Gen8VideoShared {
 public:
  static constexpr uint32_t kEngines = 2;   // VCS0, VCS1

  explicit Gen8VideoShared(allocators::IAllocator& allocator) : sessions_(allocator) {}
  Gen8VideoShared(const Gen8VideoShared&) = delete;
  Gen8VideoShared& operator=(const Gen8VideoShared&) = delete;

  kernel::Mutex& engine_lock(uint32_t index) { return engines_[index].lock; }
  // Read under an engine lock: the device is open (initialized, not shut down, not suspended) and its GT is the one sessions use.
  bool open() const { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE) == State::Open; }
  IntelGen8Gt* gt() const { return __atomic_load_n(&gt_, __ATOMIC_ACQUIRE); }

 private:
  friend class IntelGen8VideoDevice;
  friend class Gen8VideoEngineSession;
  enum class State : uint8_t { Closed, Open, Suspended };
  // Taken once per picture (milliseconds apart), so the two locks are not kept on lines of their own.
  struct Engine {
    kernel::Mutex lock;
    uint32_t sessions = 0;      // under mutex_
    bool present = false;
  };

  kernel::Mutex mutex_;
  State state_ = State::Closed;     // written under mutex_, read with atomics
  IntelGen8Gt* gt_ = nullptr;       // the same
  Engine engines_[kEngines];
  List<Gen8VideoEngineSession*> sessions_;   // under mutex_
};

// The engine half of a session. Not thread-safe by itself: its owner is one IVideoDecoder, called by one thread at a time.
class Gen8VideoEngineSession {
 public:
  static constexpr uint64_t kPictureTimeoutUs = 1'000'000;   // 13.1 gives none: status file
  static constexpr uint64_t kBitstreamPadding = 64;          // zeros behind the data, for what the engine reads ahead

  Gen8VideoEngineSession(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared);
  ~Gen8VideoEngineSession();
  Gen8VideoEngineSession(const Gen8VideoEngineSession&) = delete;
  Gen8VideoEngineSession& operator=(const Gen8VideoEngineSession&) = delete;

  // Registers `owner` with the device and picks its engine. False when the device is not open or memory runs out.
  [[nodiscard]] bool attach(IGen8VideoSession& owner);
  // Unregisters and releases the engine memory (the owner's destructor). Safe when not attached.
  void detach();
  bool attached() const { return owner_ != nullptr; }
  Gen8Engine engine() const { return engine_; }
  uint32_t engine_index() const { return engine_ == Gen8Engine::Vcs1 ? 1u : 0u; }

  // Everything below runs with the engine lock held (Gen8VideoEngineLease) and the lease's usable() true.
  // The session's context, made on the first picture. NotReady when the GT refuses (not running); OutOfMemory.
  [[nodiscard]] MemStatus ensure_context(IntelGen8Gt& gt);
  // `buffer` at least `bytes` long (reallocated, contents lost, when it is shorter). Cached GGTT memory, page aligned.
  [[nodiscard]] MemStatus ensure_buffer(IntelGen8Gt& gt, Gen8GgttBuffer& buffer, uint64_t bytes);
  // The pieces one after another in the bitstream buffer, then kBitstreamPadding zeros; `*bytes` the data length (without padding).
  [[nodiscard]] MemStatus upload_bitstream(IntelGen8Gt& gt, ArrayView<const ConstByteView> pieces, uint64_t* bytes);
  uint64_t bitstream_ggtt() const { return bitstream_.ggtt(); }
  uint64_t bitstream_buffer_bytes() const { return bitstream_.bytes(); }   // whole pages: the upper bound the engine may read to
  // A writer over the batch buffer, at least `dwords` long plus the status store and the batch end.
  [[nodiscard]] MemStatus begin_batch(IntelGen8Gt& gt, uint64_t dwords, intel_mem::IntelMemCommandWriter* writer);
  // The batch written into `writer` (from begin_batch) closed with the decode status store and MI_BATCH_BUFFER_END, submitted on the
  // session's context and waited for (kPictureTimeoutUs); `*status` the 13.5 decode set read back. Timeout leaves the request to the
  // GT's hang recovery (the memory stays until release); Invalid if a reset cancelled it.
  [[nodiscard]] MemStatus run(IntelGen8Gt& gt, intel_mem::IntelMemCommandWriter& writer, Gen8VideoStatusSet set, Gen8VideoStatusBlock* status);
  bool released() const { return released_; }
  uint64_t pictures_run() const { return runs_; }

 private:
  friend class IntelGen8VideoDevice;
  // Takes the engine lock: the owner's memory (release_engine), then the context (destroyed, which drains or resets its engine first)
  // and the buffers. Nothing when already released.
  void release_all(IntelGen8Gt* gt);
  void release(IntelGen8Gt* gt);

  allocators::IAllocator& allocator_;
  SharedPointer<Gen8VideoShared> shared_;
  IGen8VideoSession* owner_ = nullptr;
  Gen8Engine engine_ = Gen8Engine::Vcs0;
  UniquePointer<IntelGen8Context> context_;
  Gen8GgttBuffer bitstream_, batch_, status_;
  bool released_ = false;
  uint64_t runs_ = 0;
};

// The engine lock of a session held for one picture. usable(): the device is open and the session's memory is still there.
class Gen8VideoEngineLease {
 public:
  Gen8VideoEngineLease(Gen8VideoShared& shared, Gen8VideoEngineSession& session);
  ~Gen8VideoEngineLease() { shared_.engine_lock(index_).unlock(); }
  Gen8VideoEngineLease(const Gen8VideoEngineLease&) = delete;
  Gen8VideoEngineLease& operator=(const Gen8VideoEngineLease&) = delete;
  bool usable() const { return gt_ != nullptr; }
  IntelGen8Gt& gt() const { return *gt_; }

 private:
  Gen8VideoShared& shared_;
  uint32_t index_;
  IntelGen8Gt* gt_ = nullptr;
};

class IntelGen8VideoDevice final : public IIntelGen8VideoPart {
 public:
  // The largest picture the sessions take: the picture commands at most 256 x 256 macroblocks (13.1); MPEG-2 slices stay in one
  // macroblock row and MFD_MPEG2_BSD_OBJECT counts at most 255 macroblocks (13.3).
  static constexpr uint32_t kMaxWidthMbs = 256, kMaxHeightMbs = 256, kMaxMpeg2WidthMbs = 255;
  static constexpr uint32_t kExpectedSessions = 8;

  IntelGen8VideoDevice(allocators::IAllocator& allocator, IntelGen8Gt& gt);
  ~IntelGen8VideoDevice() { shutdown(); }
  IntelGen8VideoDevice(const IntelGen8VideoDevice&) = delete;
  IntelGen8VideoDevice& operator=(const IntelGen8VideoDevice&) = delete;

  const char* name() const override { return "Intel Gen8 video engine (MFX)"; }
  // Open when the GT runs with a video engine; false otherwise (or memory for the shared state ran out).
  bool initialize() override;
  // Closed: every live session's context and buffers released (each waits for its picture in progress), later pictures refused and
  // later sessions not made. Safe to call more than once.
  void shutdown() override;
  // 15.3: new pictures are refused while suspended (their lines stay grey); a picture in progress ends first. Not open: nothing.
  void suspend() override;
  void resume() override;
  bool open() const override { return shared_ && shared_->open(); }

  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_; }
  uint32_t live_sessions() const;

 private:
  allocators::IAllocator& allocator_;
  IntelGen8Gt& gt_;
  SharedPointer<Gen8VideoShared> shared_;
  VideoCodecInfo info_;
  const char* summary_ = "";
};

// The instance's factory (IntelGen8Instance::set_video_factory).
UniquePointer<IIntelGen8VideoPart> gen8_make_video(allocators::IAllocator& allocator, IntelGen8Gt& gt);

}  // namespace hardware::intel_gen8
