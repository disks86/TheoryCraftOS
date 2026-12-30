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

// A VC-1 decoding session on the video (BSD) engine of Ivy Bridge, Bay Trail and Haswell (status file I2; Video companion sections 1,
// 2 and 5). The CPU decoder (Vc1Decoder, src/Hardware/VideoCodec/Software) reads the sequence, entry point and picture headers and the
// bit planes, keeps the reference pictures and the display order; it hands each picture to this class through its offload interface,
// which builds the picture's batch with build_vc1_decode() (IntelGen7Mfx), runs it on the engine and reads the decoded frame back into
// the CPU decoder's picture (whose pool slot is also the engine surface the later pictures predict from):
//
//  - per pool slot: the NV12 surface (Y-tiled, rules 4 and 5), the direct MV buffer a P or skipped picture writes and the B pictures
//    that follow read (section 2: 8192 bytes per macroblock row), and the state of step 4 (each field's picture type, the frame coding
//    mode, the intensity compensations later P pictures recorded on it);
//  - the scratch buffers of section 2 (intra row store, the 7 x 64-byte deblocking row store, the BSD/MPC row store) and the bit plane
//    buffer of step 2 (the CPU decoder's planes repacked);
//  - a skipped picture's surface: a copy of its reference's (the CPU decoder copies the frame itself, and gives no position of the
//    picture's macroblock layer for the batch of skipped macroblocks that section 5 describes; status file gap);
//  - the frame and its slices in the bitstream buffer, each from its first macroblock's byte on as the engine reads it (step 5, with
//    the emulation-prevention bytes written afresh from there: vc1_engine_unit());
//  - the picture state derived from the headers (gen7_vc1_picture(); the derivation is not in the document, Video companion section
//    10, see the status file's gaps).
//
// Taken: Simple, Main and Advanced profile progressive sequences up to 4096 x 4096. Interlaced sequences are decoded on the CPU, whole
// sequences at a time: for an offloaded interlaced picture the CPU decoder reads the header only as far as UVSAMP (its interface expects
// an engine that parses the rest), while the long-format picture state needs every field of it and the bit planes (integration
// request R16). The CPU decoder itself keeps range-reduced sequences, and applies an entry point's range mapping to the engine's
// reconstruction. A picture whose batch fails (or whose reference the engine never decoded) is left grey and counted
// (statistics().errors).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoEngine.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_gen7 {

// MFD_VC1_LONG_PIC_STATE's values for a progressive picture from the CPU decoder's headers (section 5). `planes_present`: the picture
// has a bit plane that is not coded raw (the bit plane buffer is given). The direct MV validity is the caller's (it depends on the
// backward reference's surface). False for what the engine is not given: an interlaced picture, a range-reduced sequence, a frame
// transform type outside the four of TTFRM.
[[nodiscard]] bool gen7_vc1_picture(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, bool planes_present, Vc1Picture* out);

class IntelGen7Vc1Decoder final : public IVideoDecoder, private vc1::IOffload {
 public:
  static constexpr uint64_t kBitstreamPadding = 64;   // zeros behind the last unit (the engine reads ahead)

  // `engine` is shared with the device and the other sessions (a session may outlive the device: the engine is then not usable).
  IntelGen7Vc1Decoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config);
  ~IntelGen7Vc1Decoder();
  IntelGen7Vc1Decoder(const IntelGen7Vc1Decoder&) = delete;
  IntelGen7Vc1Decoder& operator=(const IntelGen7Vc1Decoder&) = delete;

  // Simple and Main profile: the codec configuration is the 4-byte sequence header (STRUCT_C) and the config's width and height the
  // coded size; Advanced profile: empty, or the sequence header and entry point units. False when the CPU decoder refuses them or the
  // engine is not usable.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For tests and the log.
  uint64_t pictures_decoded() const { return decoded_; }
  uint64_t pictures_failed() const { return failed_; }
  uint64_t skipped_pictures() const { return skipped_; }
  Gen7VideoFailure last_failure() const { return last_failure_; }

 private:
  // vc1::IOffload
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;

  [[nodiscard]] bool open_stream(uint32_t width_mbs, uint32_t height_mbs);
  void release_buffers();
  [[nodiscard]] bool failed(Gen7VideoFailure failure, int slot);
  [[nodiscard]] bool fill_bitstream(const vc1::OffloadPicture& o, bool advanced);

  SharedPointer<IntelGen7VideoEngine> owner_;
  IntelGen7VideoEngine& engine_;
  DecoderConfig config_;
  Vc1Decoder cpu_;
  bool prepared_ = false;
  uint32_t width_mbs_ = 0, height_mbs_ = 0;
  Gen7Nv12Layout layout_;
  MfxScratchSizes sizes_;
  Gen7VideoBuffer surfaces_[vc1::kPoolSize];
  Gen7VideoBuffer direct_mv_[vc1::kPoolSize];
  Vc1SurfaceState state_[vc1::kPoolSize];
  bool engine_picture_[vc1::kPoolSize] = {};   // the surface holds what the engine decoded for the slot's picture
  Gen7VideoBuffer intra_row_, deblocking_row_, bsd_mpc_, bitplane_, bitstream_, batch_;
  List<Vc1Slice> slices_;
  Gen7ContextHangState hang_;
  Gen7VideoFailure last_failure_ = Gen7VideoFailure::None;
  uint64_t decoded_ = 0, failed_ = 0, skipped_ = 0;
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
};

}  // namespace hardware::intel_gen7
