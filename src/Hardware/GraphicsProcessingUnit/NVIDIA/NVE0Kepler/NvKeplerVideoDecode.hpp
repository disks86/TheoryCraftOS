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

// Video decode on the Kepler VP5 engines (docs/Hardware/Nvidia/NVE0Kepler.Video.md, NVE0Kepler.md 13.2; status file L3), as a
// hardware::IVideoCodecDevice (docs/Hardware/DriverArchitecture.md 4.5).
//
// NvKeplerVdCore is the engine side every session shares: one channel VM (9.1-9.5) and three channels, one on each video runlist
// (MSVLD, MSPDEC, MSPPP: on Kepler a channel feeds exactly one engine, Video.md 1), each with its 256-byte engine context (10.3,
// NvKeplerVideoContext) and the engine's class bound on subchannel 2; a fence page (4 KiB, mapped for the CPU through BAR1) with one word
// per channel that the engines' completion semaphores (0x0240-0x0248 with EXECUTE bit 0) write; and a range of VRAM the sessions take
// their buffers from. open() proves each engine answers with the semaphore-only release (method 0x0304) before anything decodes.
//
// NvKeplerH264Decoder is an H.264 session (IVideoDecoder). H264StreamParser reads the parameter sets and slice headers, and h264::Dpb
// (the CPU decoder's own rules) decides order counts, reference marking, the slots pictures live in and the display order. For each
// picture (a frame or a field) the session
//   1. keeps the buffers of Video.md 4 for the coded size with 16 references (two bitstream and two intermediate buffers used by frame
//      sequence number & 1, the reference buffer with its 17 picture slots, the null slot and the temporary area), all VRAM of kind
//      0xfe, the bitstream buffers also mapped for the CPU with that kind;
//   2. waits until the VP stage of the frame that last used the buffer pair is done, then writes the BSP picture parameters (5.2), the
//      stream parameters (5.1), the VP picture parameters (6.2) with the DPB's references, a cleared status area and the slices of the
//      picture, each behind a 00 00 01 start code, with the H.264 end sequence;
//   3. submits BSP (5.4) on the MSVLD channel, and VP (6.3) on the MSPDEC channel behind a host ACQ_GEQ on BSP's fence (10.8), the
//      strict order of Video.md 9; nothing waits on the CPU yet.
// receive() takes the next picture in display order and runs MSPPP (8) behind an acquire on the VP fence of that picture into one pair
// of output surfaces (two-layer R8 and R8G8 arrays, one layer per field, block linear, mapped for the CPU with their kind), waits for it,
// and reads the fields back interleaved into an NV12 frame, cropped as the SPS says and converted to the configured format. A
// monochrome stream's chroma is mid-grey. The firmware's status area (7) of a buffer pair is read when the pair is used again: a parse
// status other than 2 or a VP status above 1 is counted in statistics().errors (the picture, concealed by the firmware, is kept).
//
// A picture the engines cannot take (VRAM, a stream the 24-bit length cannot describe, slice groups, the engines closed or lost) comes
// out mid-grey and is counted, as the CPU decoder shows what it cannot decode. A gap in frame_num (8.2.5.2) is filled with
// "non-existing" frames whose slots keep whatever they held (the standard leaves their samples open).
//
// Locking. NvKeplerVdCore has its own kernel::Mutex, held for a whole session call (submit, receive) and by open() and close(); calls
// into the NvKeplerDevice, the FIFO, the channels and the VM are made with the owner's lock (`device_lock`, the instance's mutex) taken
// as well, briefly, and never while waiting for a fence. The order is always core lock, then device lock: the owner calls open() and
// close() without holding its own lock (NvKeplerInstance does so before it stops or suspends the device). close() hands every session's
// memory back (the sessions are told and start again at the next IDR picture once the core is open again); sessions keep the core alive
// through a SharedPointer, so a session may outlive the device and the instance: its calls then fail.
//
// Never run on hardware: the firmware is NVIDIA's (8.1) and only the host model of the engines has run these sequences.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVp.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_kepler {

struct NvKeplerVdConfig {
  uint64_t vram_start = 0, vram_bytes = 0;   // the range the sessions' buffers come from (required, big-page aligned)
  uint32_t push_words = 0x400;               // the push segment of each channel
  uint64_t wait_us = 2'000'000;              // what one wait for a fence may take
};

// A range of VRAM a session owns: mapped in the core's VM with its kind and, for the CPU, through BAR1 with the same kind.
struct NvKeplerVdArea {
  uint64_t vram = 0, bytes = 0;
  NvKeplerMapping map;
  bool bar1_mapped = false;
  uint64_t bar1 = 0;
  ByteView cpu;
  bool valid() const { return bytes != 0; }
  uint64_t va() const { return map.va; }
};

// What the core tells a session when it closes (with the core lock held): the session forgets its buffers (the core frees them).
class INvKeplerVdSession {
 public:
  virtual void engine_closed() = 0;

 protected:
  constexpr INvKeplerVdSession() = default;
  ~INvKeplerVdSession() = default;
};

class NvKeplerVdCore {
 public:
  NvKeplerVdCore(allocators::IAllocator& allocator, driver::ITimeSource& time, kernel::Mutex* device_lock);
  ~NvKeplerVdCore() { close(); }
  NvKeplerVdCore(const NvKeplerVdCore&) = delete;
  NvKeplerVdCore& operator=(const NvKeplerVdCore&) = delete;

  // The VM, the three channels with their contexts and classes, the fence page, each engine's semaphore-only release waited for. False
  // (status() says which step) when the device does not run, a video engine is not running (no firmware), a configuration is out of
  // range, memory runs out or an engine does not answer; nothing stays allocated then. Called without the device lock.
  [[nodiscard]] bool open(NvKeplerDevice& device, const NvKeplerVdConfig& config);
  // Every session's buffers, the channels, the contexts and the VM go. Called without the device lock, while the device still runs.
  void close();
  bool is_open() const;
  const char* status() const { return status_; }
  uint32_t generation() const { return generation_; }   // counts open()s: a session's buffers belong to one
  const NvKeplerChannel* channel(NvKeplerVpStage stage) const;
  uint64_t fence_va() const { return fence_.va(); }
  uint64_t vram_start() const { return vram_start_; }
  uint64_t vram_end() const { return vram_end_; }
  uint64_t vram_free() const { return vram_.free_bytes(); }
  uint32_t fences_waited() const { return fences_; }
  // Channels close() could not destroy even after the device recovered them (the hardware kept them).
  uint32_t retire_failures() const { return retire_failures_; }

  // ---- For sessions, with the core lock held (Lease) ----
  class Lease {
   public:
    explicit Lease(NvKeplerVdCore& core) : core_(core) { core_.lock_.lock(); }
    ~Lease() { core_.lock_.unlock(); }
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    bool usable() const { return core_.open_ && !core_.lost_; }

   private:
    NvKeplerVdCore& core_;
  };
  void attach(INvKeplerVdSession* session);   // (lease held)
  void detach(INvKeplerVdSession* session);
  [[nodiscard]] bool allocate(uint64_t bytes, bool cpu, NvKeplerVdArea& out);   // kind 0xfe, 256-byte aligned
  void release(NvKeplerVdArea& area);
  // One job on a stage's channel: an acquire of `after`'s fence >= `after_value` first (when `after` is not the stage itself), the codec
  // selected when the channel last ran another, then `emit` with the stage's completion semaphore (the next payload), submitted.
  // `*released` is the payload the job releases. False when the job was refused (OutOfMemory, BadArgument: nothing submitted, the
  // core stays usable) or the submission failed (the core is lost).
  template <typename Emit>
  [[nodiscard]] NvKeplerStatus run(NvKeplerVpStage stage, NvKeplerVpCodec codec, NvKeplerVpStage after, uint32_t after_value, Emit&& emit,
                                   uint32_t* released);
  // Waits until the stage's fence has reached `value`. False when it does not in time or the channel was recovered (the core is lost).
  [[nodiscard]] bool wait(NvKeplerVpStage stage, uint32_t value);
  bool reached(NvKeplerVpStage stage, uint32_t value) const;

 private:
  struct Lane {
    UniquePointer<NvKeplerChannel> channel;
    NvKeplerVideoContext context;
    List<uint32_t> words;
    Optional<nv_memfifo::NvMemFifoPushWriter> push;
    uint32_t sequence = 0;     // the last payload a job releases
    uint32_t fence_offset = 0;
    int codec = -1;            // the codec selected on the channel (-1: none yet)
    explicit Lane(allocators::IAllocator& allocator) : words(allocator) {}
  };
  class DeviceGuard {
   public:
    explicit DeviceGuard(kernel::Mutex* lock) : lock_(lock) {
      if (lock_ != nullptr) lock_->lock();
    }
    ~DeviceGuard() {
      if (lock_ != nullptr) lock_->unlock();
    }
    DeviceGuard(const DeviceGuard&) = delete;
    DeviceGuard& operator=(const DeviceGuard&) = delete;

   private:
    kernel::Mutex* lock_;
  };

  Lane& lane(NvKeplerVpStage stage) { return stage == NvKeplerVpStage::Bsp ? bsp_ : stage == NvKeplerVpStage::Vp ? vp_ : ppp_; }
  const Lane& lane(NvKeplerVpStage stage) const { return stage == NvKeplerVpStage::Bsp ? bsp_ : stage == NvKeplerVpStage::Vp ? vp_ : ppp_; }
  [[nodiscard]] bool open_fail(const char* step);
  void close_locked();
  [[nodiscard]] bool create_lane(NvKeplerVpStage stage, NvKeplerEngineKind kind, NvKeplerVideoEngine engine, uint32_t fence_offset);
  [[nodiscard]] bool submit(Lane& lane);
  [[nodiscard]] bool lose(const char* message);
  [[nodiscard]] bool allocate_locked(uint64_t bytes, uint8_t kind, bool cpu, NvKeplerVdArea& out);
  void release_locked(NvKeplerVdArea& area);
  uint32_t fence_word(const Lane& lane) const;

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  kernel::Mutex* device_lock_;
  // Fair (handed to the longest waiter): sessions take it again right after letting it go, and close() and open() from the owner must not
  // wait behind them for as long as they keep decoding.
  mutable kernel::Mutex lock_{true};
  NvKeplerDevice* device_ = nullptr;
  NvKeplerVdConfig config_;
  bool open_ = false, lost_ = false;
  const char* status_ = "not open";
  uint32_t generation_ = 0;
  uint32_t fences_ = 0;
  uint32_t retire_failures_ = 0;
  UniquePointer<NvKeplerVm> vm_;
  Lane bsp_, vp_, ppp_;
  NvKeplerVdArea fence_;
  uint64_t vram_start_ = 0, vram_end_ = 0;
  RangeAllocator<256> vram_;
  List<INvKeplerVdSession*> sessions_;
};

// An H.264 decode session (see the top of this file).
class NvKeplerH264Decoder final : public IVideoDecoder, private INvKeplerVdSession {
 public:
  NvKeplerH264Decoder(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, const DecoderConfig& config);
  ~NvKeplerH264Decoder();
  NvKeplerH264Decoder(const NvKeplerH264Decoder&) = delete;
  NvKeplerH264Decoder& operator=(const NvKeplerH264Decoder&) = delete;

  // Reads the avcC record when there is one and joins the core. False for a bad record, an output format that does not exist, a
  // closed core or no memory.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the Properties window.
  uint64_t pictures_decoded() const { return decoded_; }      // submitted to the engines (a field is a picture)
  uint64_t pictures_failed() const { return failed_; }        // left grey
  uint64_t error_reports() const { return error_reports_; }   // the status area named a parse or decode error
  const NvKeplerVpLayout& layout() const { return layout_; }

 private:
  struct Geometry {
    uint32_t mb_width = 0, mb_height = 0;   // frame macroblocks
    uint32_t width = 0, height = 0;         // after cropping
    uint32_t crop_left = 0, crop_top = 0;
    bool monochrome = false, full_range = false;
  };
  static constexpr uint32_t kSlots = kNvKeplerVpMaxH264References + 1;

  void engine_closed() override;
  void release_buffers();
  [[nodiscard]] bool configure(const h264::Sps& sps);
  [[nodiscard]] NvKeplerStatus ensure_buffers(uint64_t stream_bytes);
  void decode_picture(ConstByteView access_unit, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] NvKeplerStatus decode_locked(ConstByteView access_unit, ArrayView<const H264Slice> group, const h264::Sps& sps,
                                             const h264::Pps& pps, h264::PictureInfo& cur);
  [[nodiscard]] bool reuse_pair(uint32_t pair);
  [[nodiscard]] bool read_picture(uint32_t slot, const h264::PictureInfo& picture);
  static bool prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);

  SharedPointer<NvKeplerVdCore> core_;
  DecoderConfig config_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[kSlots];
  bool attached_ = false;
  bool configured_ = false, waiting_for_idr_ = true;
  Geometry geometry_;
  NvKeplerVpLayout layout_;
  NvKeplerVpOutput output_;
  uint32_t generation_ = 0;        // the core's, when the buffers were made
  bool buffers_ = false;
  NvKeplerVdArea bitstream_[2], intermediate_[2], reference_, luma_, chroma_;
  uint32_t pair_vp_[2] = {0, 0};          // the VP fence of the frame that last used each buffer pair
  uint32_t pair_sequence_[2] = {0, 0};    // and its frame sequence number
  bool pair_used_[2] = {false, false};
  uint32_t slot_vp_[kSlots] = {};         // the VP fence of the picture in each slot
  bool slot_ready_[kSlots] = {};          // the slot holds a picture the engines decoded
  bool slot_stale_[kSlots] = {};          // the slot's picture went into the buffer without the engines (a closed core, a failed picture)
  uint32_t sequence_ = 0;                 // frame sequence numbers
  VideoFrameBuffer nv12_, out_;
  uint64_t decoded_ = 0, failed_ = 0, error_reports_ = 0;
  VideoCodecStatistics stats_;
};

// The IVideoCodecDevice of a Kepler GPU whose three decode engines run: H.264, MPEG-1/2 and VC-1 decode (the last two in
// NvKeplerVideoSessions.hpp), no encode (MSENC, Video.md 10: no source describes its interface).
class NvKeplerVideoCodec final : public IVideoCodecDevice {
 public:
  NvKeplerVideoCodec(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, PciAddress location, uint64_t vram_bytes);
  const char* name() const override { return "NVIDIA Kepler VP5 video decoder"; }
  // The instance opens the core; initialize() only says whether it is open. shutdown() closes it (every session's buffers go).
  bool initialize() override { return core_->is_open(); }
  void shutdown() override { core_->close(); }
  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return "NVIDIA Kepler VP5: MSVLD, MSPDEC, MSPPP (H.264, MPEG-1/2 and VC-1 decode)"; }
  bool gpu_location(PciAddress* out) const override;
  uint64_t gpu_memory_bytes() const override { return vram_bytes_; }
  const char* firmware_status() const override;
  NvKeplerVdCore& core() { return *core_; }

 private:
  allocators::IAllocator& allocator_;
  SharedPointer<NvKeplerVdCore> core_;
  PciAddress location_;
  uint64_t vram_bytes_;
  VideoCodecInfo info_;
};

// ---- NvKeplerVdCore::run (in the header: every session's file instantiates it) ----

template <typename Emit>
NvKeplerStatus NvKeplerVdCore::run(NvKeplerVpStage stage, NvKeplerVpCodec codec, NvKeplerVpStage after, uint32_t after_value, Emit&& emit,
                                   uint32_t* released) {
  if (!open_ || lost_) [[unlikely]] return NvKeplerStatus::BadState;
  Lane& l = lane(stage);
  nv_memfifo::NvMemFifoPushWriter& push = l.push.value();
  push.reset();
  const uint32_t next = l.sequence + 1;
  // 10.8: the host waits (ACQ_GEQ, switching to other channels meanwhile) until the stage this job reads from has released its value.
  // The acquire opens the segment, so a host that stops at it and fetches the entry again later starts with the acquire.
  if (after != stage) {
    uint32_t semaphored = 0;
    if (!nv_memfifo::nvmf_semaphored_value(device_->fifo()->instmem().memfifo(), nv_memfifo::NvMemFifoSemaphoreOp::AcquireGeq, true, false,
                                           false, &semaphored) ||
        !push.semaphore(kNvKeplerVpSubchannel, fence_.va() + lane(after).fence_offset, after_value, semaphored)) [[unlikely]] {
      push.reset();
      return NvKeplerStatus::OutOfMemory;
    }
  }
  const int selected = static_cast<int>(codec);
  if (l.codec != selected) {
    const NvKeplerStatus s = nvk_vp_select_codec(push, stage, codec);
    if (s != NvKeplerStatus::Ok) [[unlikely]] {
      push.reset();
      return s;
    }
  }
  NvKeplerVpSemaphore semaphore;
  semaphore.address = fence_.va() + l.fence_offset;
  semaphore.payload = next;
  const NvKeplerStatus s = emit(push, semaphore);
  if (s != NvKeplerStatus::Ok) [[unlikely]] {
    push.reset();
    return s;
  }
  {
    DeviceGuard guard(device_lock_);
    if (!submit(l)) [[unlikely]] {
      push.reset();
      return NvKeplerStatus::DeviceLost;
    }
  }
  push.reset();
  l.sequence = next;
  l.codec = selected;
  *released = next;
  return NvKeplerStatus::Ok;
}

}  // namespace hardware::nv_kepler
