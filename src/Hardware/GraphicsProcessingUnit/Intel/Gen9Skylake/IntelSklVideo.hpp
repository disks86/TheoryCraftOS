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

// The video decode engines of a Gen9 GT as an IVideoCodecDevice (docs/Hardware/Intel/Gen9Skylake.md 13; the Media companion 1, 2 and 5;
// contract 4.5), on the client submission of IntelSklClient.
//
//  - IntelSklVideoDevice: what the instance offers through video_codec(). It announces only the codecs whose sessions are written
//    (H.264 decode, IntelSklAvcDecoder; MPEG-2 decode, IntelSklMpeg2Decoder; VC-1 decode, IntelSklVc1Decoder; HEVC decode on the HCP pipeline of VCS0,
//    IntelSklHevcDecoder; VP9 decode on the same pipeline where the part has it, IntelSklVp9Decoder; JPEG decode, IntelSklJpegDecoder;
//    H.264 encode in VDEnc mode with a constant quantiser, IntelSklAvcEncoder); create_decoder() and create_encoder() for any other
//    codec return an empty pointer, as info() says. The rest of the table of 13 is open in the status file (K2).
//  - SklVideoShared: what the device and its sessions share, kept alive by every session (SharedPointer), so a session the caller still
//    holds after the device shut down only finds the engine gone: the GT pointer, the open/suspended/closed state, one lock per VDBox (a
//    picture is one batch, so a picture holds its engine's lock from the batch build to the read-back) and the registry of live sessions
//    (their GPU memory goes back before the GT does).
//  - SklVideoSession: the engine half of one session: a client context of its own on VCS0 or VCS1 (13: two VDBoxes on GT3 and GT4; MFX
//    work can go to either, the one with fewer sessions takes a new one), client buffers that grow on demand, the bitstream upload and
//    run(): the job's commands (Media 2: MI_FLUSH_DW with the video bit first and last), the decode status registers of Media 5 stored
//    with MI_STORE_REGISTER_MEM, MI_BATCH_BUFFER_END; submitted, waited for and the status read back.
//
// Lock order: SklVideoShared's mutex (registry, state) before an engine lock. Session code that touches GPU memory holds its engine's
// lock (SklVideoLease) and checks there that the device is open and the session's memory is still there.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklClient.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGt.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_skl {

// Media companion 5: the decode status registers of the first VDBox; the second (VCS1, GT3 and GT4) has them 0xA000 higher. The HCP
// registers exist on VCS0 only (the HCP unit is in VDBox 0 alone).
inline constexpr uint32_t kMfxErrorFlag = 0x12800;
inline constexpr uint32_t kMfxFrameCrc = 0x12850;
inline constexpr uint32_t kMfxMbCount = 0x12868;
inline constexpr uint32_t kHcpDecStatus = 0x1E900;
inline constexpr uint32_t kHcpCabacStatus = 0x1E904;
inline constexpr uint32_t kSecondVdboxDelta = 0xA000;
// The encode status registers of the same table.
inline constexpr uint32_t kMfcBitstreamByteCountFrame = 0x128A0;
inline constexpr uint32_t kMfcBitstreamSeBitCountFrame = 0x128A4;
inline constexpr uint32_t kMfcImageStatusCtrl = 0x128B8;
inline constexpr uint32_t kMfcAvcNumSlices = 0x12954;
constexpr uint32_t vdbox_register(Engine engine, uint32_t vcs0_offset) {
  return vcs0_offset + (engine == Engine::Vcs1 ? kSecondVdboxDelta : 0u);
}

// Which status registers run() stores behind a job (Media 5): the MFX decode ones (MPEG-2, VC-1, JPEG, H.264), the HCP ones (HEVC, VP9,
// VCS0 only) or the MFC encode ones (H.264 VDEnc: the frame's byte and syntax-element bit counts, the image status, the slice count).
enum class SklStatusSet : uint8_t { Mfx, Hcp, MfcEncode };

// Which VDBox a session may use: either (MFX work, 13) or VCS0 alone (work with HCP or SFC commands, 13).
enum class SklEngineChoice : uint8_t { Any, Vcs0Only };

// What run() reads back after a picture (Media 5).
struct SklDecodeStatus {
  uint32_t error_flags = 0;   // MFX_ERROR_FLAG; for an HCP job HCP_CABAC_STATUS (what the iHD driver reports as the error status)
  uint32_t frame_crc = 0;     // MFX_FRAME_CRC (MFX jobs)
  uint32_t mb_count = 0;      // MFX_MB_COUNT (MFX jobs)
  uint32_t dec_status = 0;    // HCP_DEC_STATUS (HCP jobs)
  uint32_t encoded_bytes = 0; // MFC_BITSTREAM_BYTECOUNT_FRAME (encode jobs)
  uint32_t se_bits = 0;       // MFC_BITSTREAM_SE_BITCOUNT_FRAME
  uint32_t image_status = 0;  // MFC_IMAGE_STATUS_CTRL
  uint32_t slices = 0;        // MFC_AVC_NUM_SLICES
};

// The owner of a SklVideoSession (a decoder): release_engine() frees its own GPU memory (surfaces, scratch), called with the session's
// engine lock held when the device shuts down or the session detaches.
class ISklVideoSessionOwner {
 public:
  virtual void release_engine() = 0;

 protected:
  ~ISklVideoSessionOwner() = default;
};

class SklVideoSession;

class SklVideoShared {
 public:
  static constexpr uint32_t kEngines = 2;   // VCS0, VCS1

  explicit SklVideoShared(allocators::IAllocator& allocator) : sessions_(allocator) {}
  SklVideoShared(const SklVideoShared&) = delete;
  SklVideoShared& operator=(const SklVideoShared&) = delete;

  kernel::Mutex& engine_lock(uint32_t index) { return engines_[index].lock; }
  // Read under an engine lock: the device is open (started, not shut down, not suspended).
  bool open() const { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE) == State::Open; }
  IntelSklGt* gt() const { return __atomic_load_n(&gt_, __ATOMIC_ACQUIRE); }

 private:
  friend class IntelSklVideoDevice;
  friend class SklVideoSession;
  enum class State : uint8_t { Closed, Open, Suspended };
  // Taken once per picture (milliseconds apart): the two locks are not kept on lines of their own.
  struct EngineSlot {
    kernel::Mutex lock;
    uint32_t sessions = 0;   // under mutex_
    bool present = false;
  };

  kernel::Mutex mutex_;
  State state_ = State::Closed;    // written under mutex_, read with atomics
  IntelSklGt* gt_ = nullptr;       // the same
  EngineSlot engines_[kEngines];
  List<SklVideoSession*> sessions_;   // under mutex_
};

// The engine half of a session. Not thread-safe by itself: its owner is one IVideoDecoder, called by one thread at a time.
class SklVideoSession {
 public:
  static constexpr uint64_t kPictureTimeoutUs = 1'000'000;   // 13 gives none: status file
  static constexpr uint64_t kBitstreamPadding = 64;          // zeros behind the data, for what the engine reads ahead
  static constexpr uint64_t kMaxBitstreamBytes = uint64_t{1} << 29;   // the BSD objects' start offsets are 29 bits (Commands companion)
  static constexpr uint64_t kMaxBatchDwords = uint64_t{1} << 20;

  SklVideoSession(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared);
  ~SklVideoSession() { detach(); }
  SklVideoSession(const SklVideoSession&) = delete;
  SklVideoSession& operator=(const SklVideoSession&) = delete;

  // Registers `owner` with the device and picks its engine (Vcs0Only: VCS0 whatever the load). False when the device is not open or
  // memory runs out.
  [[nodiscard]] bool attach(ISklVideoSessionOwner& owner, SklEngineChoice choice = SklEngineChoice::Any);
  // Unregisters and releases the engine memory (the owner's destructor). Safe when not attached.
  void detach();
  bool attached() const { return owner_ != nullptr; }
  Engine engine() const { return engine_; }
  uint32_t engine_index() const { return engine_ == Engine::Vcs1 ? 1u : 0u; }

  // Everything below runs with the engine lock held (SklVideoLease) and the lease's usable() true.
  // Ok when the GPU is done with the session's memory (no picture of the session still runs). Busy while the last picture is still on
  // the engine (it timed out and the GT's hang recovery has not ended it yet): nothing of the session's memory may be rewritten then.
  [[nodiscard]] intel_mem::MemStatus quiescent();
  // `buffer` at least `bytes` long (reallocated, contents zero, when it is shorter).
  [[nodiscard]] intel_mem::MemStatus ensure_buffer(IntelSklGt& gt, IntelSklClientBuffer& buffer, uint64_t bytes);
  // The pieces one after another in the bitstream buffer, then kBitstreamPadding zeros; `*bytes` the data length (without padding).
  [[nodiscard]] intel_mem::MemStatus upload_bitstream(IntelSklGt& gt, ArrayView<const ConstByteView> pieces, uint64_t* bytes);
  uint64_t bitstream_address() const { return bitstream_.address(); }
  // Space for a job of up to `dwords` dwords (run() adds the status stores, the closing flush and the batch end behind it).
  [[nodiscard]] intel_mem::MemStatus begin_batch(IntelSklGt& gt, uint64_t dwords, ArrayView<uint32_t>* space);
  // The `dwords` written at the start of begin_batch()'s space, closed with MI_FLUSH_DW (video bit), the Media 5 decode status stores
  // and MI_BATCH_BUFFER_END; submitted on the session's context (made on the first picture) and waited for (kPictureTimeoutUs).
  // `*status` the registers of `set` read back (MfcEncode: the VDBox's own copies, Media 5). Timeout leaves the request to the GT's hang recovery (the memory stays until it
  // ended); Invalid when a reset lost it; NotReady when the GT takes no requests; BadArgument for HCP status on VCS1.
  [[nodiscard]] intel_mem::MemStatus run(IntelSklGt& gt, uint64_t dwords, SklDecodeStatus* status, SklStatusSet set = SklStatusSet::Mfx);
  bool released() const { return released_; }
  uint64_t pictures_run() const { return runs_; }
  const IntelSklClientContext* context() const { return context_.get(); }

 private:
  friend class IntelSklVideoDevice;
  // Takes the engine lock: the context (destroyed, which waits for it to leave the engine), then the owner's memory (release_engine)
  // and the buffers. Nothing when already released.
  void release_all();
  void release();

  allocators::IAllocator& allocator_;
  SharedPointer<SklVideoShared> shared_;
  ISklVideoSessionOwner* owner_ = nullptr;
  Engine engine_ = Engine::Vcs0;
  UniquePointer<IntelSklClientContext> context_;
  IntelSklClientBuffer bitstream_, batch_, status_;
  uint32_t last_sequence_ = 0;
  bool pending_ = false;   // last_sequence_ was submitted and not seen to end
  bool released_ = false;
  uint64_t runs_ = 0;
};

// The engine lock of a session held for one picture. usable(): the device is open and the session's memory is still there.
class SklVideoLease {
 public:
  SklVideoLease(SklVideoShared& shared, SklVideoSession& session);
  ~SklVideoLease() { shared_.engine_lock(index_).unlock(); }
  SklVideoLease(const SklVideoLease&) = delete;
  SklVideoLease& operator=(const SklVideoLease&) = delete;
  bool usable() const { return gt_ != nullptr; }
  IntelSklGt& gt() const { return *gt_; }

 private:
  SklVideoShared& shared_;
  uint32_t index_;
  IntelSklGt* gt_ = nullptr;
};

class IntelSklVideoDevice final : public IVideoCodecDevice {
 public:
  // The largest picture the MPEG-2 session takes: MFD_MPEG2_BSD_OBJECT has 8-bit macroblock positions and an 8-bit macroblock count,
  // and an MPEG-2 slice stays within one row (Commands companion; Media companion 1 caps decoding at 4096 x 4096). The VC-1 session
  // keeps to the same size (MFD_VC1_LONG_PIC_STATE's 8-bit sizes, MFD_VC1_BSD_OBJECT's 8-bit start row).
  static constexpr uint32_t kMaxWidthMbs = 255, kMaxHeightMbs = 256;
  // The HEVC and VP9 sessions: Media companion 1 (decoding up to 4096 x 4096).
  static constexpr uint32_t kMaxHevcSide = 4096;
  static constexpr uint32_t kExpectedSessions = 8;

  IntelSklVideoDevice(allocators::IAllocator& allocator, IntelSklGt& gt) : allocator_(allocator), gt_(gt) {}
  ~IntelSklVideoDevice() { shutdown(); }
  IntelSklVideoDevice(const IntelSklVideoDevice&) = delete;
  IntelSklVideoDevice& operator=(const IntelSklVideoDevice&) = delete;

  const char* name() const override { return "Intel Gen9 video engine (MFX, HCP)"; }
  // Open when the GT takes requests and has VCS0; false otherwise (or memory for the shared state ran out).
  bool initialize() override;
  // Closed: every live session's context and buffers released (each waits for its picture in progress), later pictures refused and
  // later sessions not made. Safe to call more than once.
  void shutdown() override;
  // 7.5: new pictures are refused while suspended (their lines stay grey); a picture in progress ends first. Not open: nothing.
  void suspend();
  void resume();
  bool open() const { return shared_ && shared_->open(); }

  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_; }
  uint32_t live_sessions() const;
  // How many sessions each VDBox carries (tests).
  uint32_t sessions_on(Engine engine) const;

 private:
  allocators::IAllocator& allocator_;
  IntelSklGt& gt_;
  SharedPointer<SklVideoShared> shared_;
  VideoCodecInfo info_;
  const char* summary_ = "";
};

}  // namespace hardware::intel_skl
