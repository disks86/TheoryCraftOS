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

// The system's video interface (contract 4.5: IVideoCodecDevice, IVideoDecoder) over the video decode engine of this family:
//
//  - IXeHpgVideoEngine: what a session needs of the device: memory a VCS engine reaches (with the CPU's view of it) and one batch run to
//    completion on that engine. One engine object per session (its own context on the VCS).
//  - XeHpgAvcDecoder: H.264 decode on MFX in long format (K1b1). Packets are access units, Annex B or length-prefixed after an avcC
//    record. The system's parser reads the syntax, the system's decoded picture buffer (the same one the CPU decoder uses) decides order
//    counts, reference marking, reference lists and output order, IntelXeHpgVideoAvcStream turns that into the K1b1 parameters, and every
//    picture is one batch: the frame wrapper of section 2 (XeHpgVideoFrame) around the picture and slice commands of section 3, the status
//    slot read back with read_video_status. Pictures come out in display order, cropped, converted from the engine's NV12 to the format
//    the session was configured for.
//  - XeHpgVideoCodecDevice: IVideoCodecDevice that makes those sessions on engines from an IXeHpgVideoEngines source.
//
// Failures: a stream the engine path does not take (4:2:2, transform bypass, FMO, a picture over 4096 pixels) is refused when the first
// picture's parameter sets arrive (submit() Invalid); a picture whose batch the engine reports as failed (or whose status says error) is
// shown mid-grey and counted in statistics().errors, as the CPU decoder does with what it cannot decode; an engine that hangs or stops
// answering (Dead, Timeout) fails the session: every later packet is Invalid. Nothing falls back to the CPU in the middle of a stream (the
// CPU decoder would not have the reference pictures).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvcStream.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xehpg {

// Memory an engine reaches: the CPU's view and the engine's address (page aligned, below 2^48). `handle` is the engine's (0: none).
struct XeHpgVideoBuffer {
  ByteView cpu;
  uint64_t gpu = 0;
  uint64_t handle = 0;
  bool valid() const { return handle != 0; }
};

class IXeHpgVideoEngine {
 public:
  virtual const XeHpgIdentity& identity() const = 0;
  virtual uint32_t vcs_instance() const = 0;        // the VCS the batches run on
  virtual bool ggtt_addresses() const = 0;          // the addresses are GGTT ones (a kernel batch) rather than PPGTT
  virtual uint8_t mocs() const = 0;                 // the MOCS index for the video buffers (7 bits)
  // `bytes` of zeroed memory, rounded up to whole pages. OutOfMemory / NoSpace when there is none.
  [[nodiscard]] virtual XeHpgStatus allocate(uint64_t bytes, XeHpgVideoBuffer* out) = 0;
  // Gives it back (`*buffer` becomes empty). Only for memory no batch still uses: the session calls it between batches.
  virtual void release(XeHpgVideoBuffer* buffer) = 0;
  // Runs `dwords` of commands at the start of `batch` (ending with MI_BATCH_BUFFER_END) and returns when they completed: Ok, Invalid for a
  // batch the engine failed (an engine reset abandoned it), Timeout or Dead when the engine no longer works.
  [[nodiscard]] virtual XeHpgStatus run(const XeHpgVideoBuffer& batch, uint64_t dwords) = 0;

 protected:
  ~IXeHpgVideoEngine() = default;
};

// Where the sessions' engines come from (the device: a context on a VCS per session).
class IXeHpgVideoEngines {
 public:
  virtual const XeHpgIdentity& identity() const = 0;
  // An engine for one session of `codec` (null when none can be made). Given back with close().
  virtual IXeHpgVideoEngine* open(hardware::VideoCodec codec) = 0;
  virtual void close(IXeHpgVideoEngine* engine) = 0;

 protected:
  ~IXeHpgVideoEngines() = default;
};

class XeHpgAvcDecoder final : public hardware::IVideoDecoder {
 public:
  // Largest picture the engine path takes (MFX_AVC_IMG_STATE: 256 macroblocks per side, at most 65535 macroblocks).
  static constexpr uint32_t kMaxMbsPerSide = 256;

  // `owner`: where `engine` came from; the decoder closes it there when it goes (null: the caller keeps it).
  XeHpgAvcDecoder(allocators::IAllocator& allocator, IXeHpgVideoEngine& engine, const DecoderConfig& config,
                  IXeHpgVideoEngines* owner = nullptr);
  ~XeHpgAvcDecoder();
  XeHpgAvcDecoder(const XeHpgAvcDecoder&) = delete;
  XeHpgAvcDecoder& operator=(const XeHpgAvcDecoder&) = delete;

  // Reads the avcC record of the configuration (if any) and takes the status slot. False for a bad record or no memory.
  [[nodiscard]] bool prepare();

  hardware::VideoCodec codec() const override { return hardware::VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override { return stats_; }

  // For the driver's own checks and tests.
  bool failed() const { return failed_; }                // the engine stopped working: the session takes nothing more
  uint32_t pictures_run() const { return submission_; }  // batches run on the engine
  const VideoDecodeStatus& last_status() const { return last_status_; }
  XeHpgStatus last_error() const { return last_error_; }

 private:
  struct Slot {
    XeHpgVideoBuffer surface, mv;
  };

  [[nodiscard]] bool place(uint64_t bytes, XeHpgVideoBuffer* buffer);
  void drop(XeHpgVideoBuffer* buffer);
  void release_stream();
  [[nodiscard]] bool configure_stream(const h264::Sps& sps);
  [[nodiscard]] bool ensure_slot(int slot);
  [[nodiscard]] bool ensure_bitstream(uint64_t bytes);
  [[nodiscard]] bool ensure_batch(uint64_t dwords);
  void fill_grey(int slot);
  static bool prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous);
  bool decode_picture(ArrayView<const H264Slice> group, uint64_t packet_bytes, int64_t pts);
  [[nodiscard]] XeHpgStatus build_and_run(const AvcPictureParams& picture, ArrayView<const AvcReference> stores, const Slot& target,
                                          uint64_t packet_bytes);
  void fail(XeHpgStatus status);

  IXeHpgVideoEngine& engine_;
  IXeHpgVideoEngines* owner_;
  DecoderConfig config_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  List<AvcSliceParams> slice_params_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  Slot slots_[h264::kMaxPictures];
  const h264::Sps* sps_ = nullptr;
  int mb_w_ = 0, mb_h_ = 0;
  uint32_t pitch_ = 0, uv_row_ = 0;
  uint64_t surface_bytes_ = 0, mv_bytes_ = 0;
  bool configured_ = false;
  bool waiting_for_idr_ = true;
  bool prepared_ = false;
  bool failed_ = false;
  bool monochrome_ = false;
  XeHpgVideoBuffer deblocking_row_, intra_row_, bsd_mpc_row_, mpr_row_, bitstream_, batch_, status_;
  uint32_t submission_ = 0;
  VideoDecodeStatus last_status_;
  XeHpgStatus last_error_ = XeHpgStatus::Ok;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

// The IVideoCodecDevice of the family: H.264 decoding on the engine; everything else is not served by this device (the system's software
// device stays for it). `engines` must outlive the device and every session it made.
class XeHpgVideoCodecDevice final : public hardware::IVideoCodecDevice {
 public:
  XeHpgVideoCodecDevice(allocators::IAllocator& allocator, IXeHpgVideoEngines& engines);
  XeHpgVideoCodecDevice(const XeHpgVideoCodecDevice&) = delete;
  XeHpgVideoCodecDevice& operator=(const XeHpgVideoCodecDevice&) = delete;

  const char* name() const override { return "Intel Xe-HPG / Xe-LPG video engine"; }
  bool initialize() override;
  void shutdown() override { started_ = false; }
  const VideoCodecInfo& info() const override { return info_; }
  // A session on an engine of its own: null for another codec, a size over 4096 pixels, no engine or no memory.
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  // Encoding is not done on this device (status file K1b6c: the VDENC commands' contents are not in the document).
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_; }

 private:
  allocators::IAllocator& allocator_;
  IXeHpgVideoEngines& engines_;
  VideoCodecInfo info_;
  const char* summary_ = "";
  bool started_ = false;
};

}  // namespace hardware::intel_xehpg
