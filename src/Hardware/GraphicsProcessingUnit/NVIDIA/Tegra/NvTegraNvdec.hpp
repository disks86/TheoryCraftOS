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

// NVDEC jobs through host1x (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.4, 3 "NVDEC class C5B0", 5): the structure fields of nvdec_drv.h,
// the method program of one picture, the engine's status, the picture setup of MPEG-1/MPEG-2, and the hardware of one decoding session (its channel,
// syncpoint, buffers and surfaces) behind a link that the video device shares with its sessions.
//
//   NvTegraNvdecLink::Config c;  c.host1x = &host1x;  c.client = engine.client();  c.allocator = &allocator;
//   SharedPointer<NvTegraNvdecLink> link = SharedPointer<NvTegraNvdecLink>::make(allocator, c);
//   NvTegraNvdecSession session(link);
//   if (session.open() != NvTegraNvdecSession::Error::None) ...        // the engine powered, a channel and a syncpoint taken
//   ... session.run(methods, &status) ...                                // one picture: the program, the job, the wait, the status
//   link->shut_down();                                                   // the device goes: every session's hardware is given back
//
// Concurrency: the link's mutex serializes every use of the hardware (the engine runs one picture at a time anyway) and the registry of sessions, so
// shut_down() returns only when no job of any session is in flight and none can start. A session is used by one thread at a time (its decoder's).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideoTables.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Move.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

// --- structure fields (2.1: little-endian, bit fields from bit 0 upwards)
// Writes `value` into a field of 1, 2 or 4 bytes or a bit field (its low bits; a bit field may span bytes). False when the field is not inside
// `structure`, is an array, or `value` does not fit it.
[[nodiscard]] bool video_put(ByteView structure, const NvTegraVideoField& field, uint32_t value);
// Copies `bytes` into an array field; false unless they are exactly the field's size and the field lies inside `structure`.
[[nodiscard]] bool video_put_bytes(ByteView structure, const NvTegraVideoField& field, ConstByteView bytes);
// The value of a scalar or bit field; empty when the field does not lie inside `structure` or is an array.
[[nodiscard]] Optional<uint32_t> video_get(ConstByteView structure, const NvTegraVideoField& field);

// The name of an NVDEC error or interrupt code of clc5b0.h ("MPEG12_VLD_ERR_BITSTREAM_ERROR"); null when it has none.
const char* nvdec_error_name(uint32_t value);

// --- surfaces (2.4 step 6; the layout of the Tegra programs: pitch linear NV12, the pitch a multiple of 256 bytes, the chroma plane behind the luma
// plane, which has the height in whole macroblocks)
inline constexpr uint32_t kNvdecAlignment = 256;           // every buffer a method names: methods take address >> 8 (2.1)
inline constexpr uint32_t kNvdecMaxMbWidth = 256, kNvdecMaxMbHeight = 256;   // what this unit lets reach the engine (4096 x 4096)
struct NvTegraNvdecSurface {
  uint32_t pitch = 0;        // bytes per row, luma and interleaved chroma alike
  uint32_t rows = 0;         // luma rows (16 per macroblock row)
  uint64_t chroma_offset = 0;
  uint64_t bytes = 0;        // both planes
  bool operator==(const NvTegraNvdecSurface& other) const { return pitch == other.pitch && rows == other.rows; }
};
// Empty for a size of 0 or beyond the limits.
[[nodiscard]] Optional<NvTegraNvdecSurface> nvdec_surface(uint32_t mb_width, uint32_t mb_height);

// --- the method program (2.1)
struct NvTegraNvdecMethod {
  uint32_t method = 0;   // byte offset (nvdec_method::)
  uint32_t value = 0;
};
inline constexpr uint32_t kNvdecWordsPerMethod = 3;   // INCR(METHOD_OFFSET, 2), offset >> 2, value
inline constexpr uint32_t kNvdecMethodOffsetWord = 0x10, kNvdecMethodDataWord = 0x11;   // the class registers (2.1)
inline constexpr uint32_t kNvdecMaxMethods = 48;
inline constexpr uint32_t kNvdecProgramWords = kNvdecMaxMethods * kNvdecWordsPerMethod + 2;
// The words of one job: each method as INCR METHOD_OFFSET/METHOD_DATA, then INCR_SYNCPT of `syncpoint` with OP_DONE on the engine's class. The
// number of words written; 0 when `out` cannot hold them.
[[nodiscard]] uint32_t nvdec_program(ArrayView<const NvTegraNvdecMethod> methods, uint32_t syncpoint, const NvTegraHost1xLayout& layout, ArrayView<uint32_t> out);
// A buffer's address for a method (address >> 8); empty when it is not 256-byte aligned or does not fit 40 bits.
[[nodiscard]] Optional<uint32_t> nvdec_address(uint64_t address);
// SET_CONTROL_PARAMS as the Tegra programs send it (2.4 step 2): the codec type, GPTIMER_ON, ERR_CONCEAL_ON, ERROR_FRM_IDX 0.
uint32_t nvdec_control_params(uint32_t codec_type);

// --- the status the engine writes (nvdec_status_s, 2.4 step 8)
struct NvTegraNvdecStatus {
  uint32_t mbs_correctly_decoded = 0, mbs_in_error = 0, cycle_count = 0, error_status = 0, slice_header_error_code = 0;
  bool clean() const { return mbs_in_error == 0 && error_status == 0 && slice_header_error_code == 0; }
};
[[nodiscard]] Optional<NvTegraNvdecStatus> nvdec_read_status(ConstByteView status);

// --- MPEG-1 and MPEG-2 (nvdec_mpeg2_pic_s)
// What ends the slice data (2.4 step 4): a sequence_end_code with its padding, twice.
inline constexpr uint8_t kMpeg2Termination[16] = {0x00, 0x00, 0x01, 0xB7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xB7, 0x00, 0x00, 0x00, 0x00};
// nvdec_mpeg2_pic_s for `picture` (zeroed first): the sizes, the picture coding parameters, the matrices by position, the surface pitches, the
// stream length (the slices and the termination) and the slice count. False when `out` is smaller than the structure or a value does not fit.
[[nodiscard]] bool nvdec_mpeg2_picture_setup(const mpeg2::OffloadPicture& picture, const NvTegraNvdecSurface& surface, uint32_t stream_bytes,
                                             uint32_t slice_count, ByteView out);

// --- the link between the video device and its sessions
class NvTegraNvdecSession;

class NvTegraNvdecLink {
 public:
  struct Config {
    NvTegraHost1x* host1x = nullptr;          // started; outlives the link's shut_down()
    NvTegraEngineClient client;               // the NVDEC engine: its class, stream IDs, shared-domain flag and power (client.engine; null: always on)
    NvTegraIovaSpace* shared = nullptr;       // the shared domain the engine is attached to (client.shared_domain), else null
    allocators::IAllocator* allocator = nullptr;
    uint64_t job_timeout_us = 2'000'000;      // one picture
    // What the link serves: NVDEC (the defaults) or another Falcon engine driven the same way (2.1), such as VIC (NvTegraVic.hpp).
    uint64_t setup_bytes = 4096;              // the setup buffer (picture_setup()): the largest structure the engine is given
    uint32_t status_method = nvdec_method::kSetNvdecStatusOffset;   // run() names the status buffer with it; 0: the engine has none
  };
  static constexpr uint32_t kMaxSessions = 8;

  explicit NvTegraNvdecLink(const Config& config) : config_(config) {}
  NvTegraNvdecLink(const NvTegraNvdecLink&) = delete;
  NvTegraNvdecLink& operator=(const NvTegraNvdecLink&) = delete;

  const Config& config() const { return config_; }
  bool alive() {
    kernel::ScopedMutex guard(mutex_);
    return alive_;
  }
  uint32_t sessions() {
    kernel::ScopedMutex guard(mutex_);
    return session_count_;
  }
  // Every session's hardware given back (waiting for a job in flight), and no session can use the engine again. Idempotent.
  void shut_down();

 private:
  friend class NvTegraNvdecSession;
  Config config_;
  kernel::Mutex mutex_;
  bool alive_ = true;
  NvTegraNvdecSession* sessions_[kMaxSessions] = {};
  uint32_t session_count_ = 0;
};

// The hardware of one decoding session: the engine's power (held while open), a channel and a syncpoint, the picture setup, status, command, slice
// data and slice offset buffers, and one surface per picture slot of the decoder.
class NvTegraNvdecSession {
 public:
  enum class Error : uint8_t {
    None,
    Closed,          // the device was shut down, or open() was not called / failed
    TooMany,         // kMaxSessions are open
    Power,           // the engine did not power up
    NoChannel,       // host1x has no free channel
    NoSyncpoint,
    OutOfMemory,
    BadAddress,      // a buffer the engine cannot be told about (not below 1 << 40)
    Submit,          // the channel refused the job
    Timeout,         // the job did not finish (it was recovered by the channel)
  };
  static constexpr uint32_t kMaxSlots = 16;   // picture slots a decoder may use (mpeg2::kPoolSize of them)

  explicit NvTegraNvdecSession(SharedPointer<NvTegraNvdecLink> link) : link_(util::move(link)) {}
  ~NvTegraNvdecSession() { close(); }
  NvTegraNvdecSession(const NvTegraNvdecSession&) = delete;
  NvTegraNvdecSession& operator=(const NvTegraNvdecSession&) = delete;

  [[nodiscard]] Error open();
  void close();
  bool is_open();

  // The hardware is used inside a Use: it holds the link's mutex (so shut_down() waits for it) and says whether the session still has its hardware.
  // Everything below up to channel_index() must be called inside one.
  class Use {
   public:
    explicit Use(NvTegraNvdecSession& session);
    ~Use();
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
    bool ok() const { return ok_; }

   private:
    kernel::Mutex* mutex_ = nullptr;
    bool ok_ = false;
  };

  // Surfaces of `layout`: a different layout frees the old ones first. Each surface is allocated when first used (surface()).
  [[nodiscard]] Error set_layout(const NvTegraNvdecSurface& layout);
  const NvTegraNvdecSurface& layout() const { return layout_; }
  // The surface of a slot, allocated (zeroed) on first use; null when out of memory or `slot` is out of range.
  NvTegraBuffer* surface(uint32_t slot);
  // A buffer of `bytes` (zeroed) that the engine can be told about, for surfaces a caller keeps itself; empty when out of memory or closed.
  [[nodiscard]] UniquePointer<NvTegraBuffer> allocate(uint64_t bytes);
  // A buffer the session keeps for its decoder (given back with the rest of its hardware, so shut_down() frees it while the decoder lives): the one
  // named `index`, holding at least `bytes`. Made (zeroed) when it does not exist or is smaller, which loses what it held. Null when out of memory,
  // closed, or `index` is not below kMaxBuffers. The pointer stays valid until the same index is asked for more, or the session closes.
  static constexpr uint32_t kMaxBuffers = 24;
  NvTegraBuffer* buffer(uint32_t index, uint64_t bytes);
  // The engine's address of a buffer (for a surface its luma plane; its chroma plane is layout().chroma_offset behind it).
  uint64_t address(const NvTegraBuffer& buffer) const;

  // The slice-data buffer holds at least `bytes`, and the offset buffer `offsets` 32-bit offsets (both grown in 64 KiB / 4 KiB steps, zeroed).
  [[nodiscard]] Error reserve(uint64_t bytes, uint32_t offsets);
  ByteView slice_data() { return slices_ ? slices_->view() : ByteView(); }
  ByteView slice_offsets() { return offsets_ ? offsets_->view() : ByteView(); }
  ByteView picture_setup() { return setup_ ? setup_->view() : ByteView(); }
  const NvTegraBuffer* slice_buffer() const { return slices_.get(); }
  const NvTegraBuffer* offset_buffer() const { return offsets_.get(); }
  const NvTegraBuffer* setup_buffer() const { return setup_.get(); }
  const NvTegraBuffer* status_buffer() const { return status_.get(); }

  // One job: `methods` (to which the status method of the configuration, when it has one, and EXECUTE with AWAKEN are appended) as the program of 2.1, the CPU's writes cleaned
  // first, the status zeroed, the job submitted and waited for; the status read back. The surfaces in `written` are invalidated for the CPU.
  [[nodiscard]] Error run(ArrayView<const NvTegraNvdecMethod> methods, ArrayView<NvTegraBuffer* const> written, NvTegraNvdecStatus* status);

  uint32_t channel_index() const { return channel_ ? channel_->index() : 0; }
  allocators::IAllocator* link_allocator() const { return link_ ? link_->config().allocator : nullptr; }
  uint32_t syncpoint() const { return syncpoint_; }
  uint64_t jobs() const { return jobs_; }

 private:
  friend class NvTegraNvdecLink;
  // (the link's mutex held for all of these)
  [[nodiscard]] Error grow(UniquePointer<NvTegraBuffer>& buffer, uint64_t bytes, uint64_t step);
  void release_locked();
  [[nodiscard]] Error allocate_locked(UniquePointer<NvTegraBuffer>& buffer, uint64_t bytes, bool gather);

  SharedPointer<NvTegraNvdecLink> link_;
  bool open_ = false;           // registered with the link and holding the hardware
  bool powered_ = false;
  NvTegraChannel* channel_ = nullptr;
  uint32_t syncpoint_ = 0;
  bool has_syncpoint_ = false;
  NvTegraNvdecSurface layout_;
  UniquePointer<NvTegraBuffer> setup_, status_, gather_, slices_, offsets_;
  UniquePointer<NvTegraBuffer> surfaces_[kMaxSlots];
  UniquePointer<NvTegraBuffer> buffers_[kMaxBuffers];
  uint64_t jobs_ = 0;
};

const char* nvdec_session_error_name(NvTegraNvdecSession::Error error);

}  // namespace hardware::nv_tegra
