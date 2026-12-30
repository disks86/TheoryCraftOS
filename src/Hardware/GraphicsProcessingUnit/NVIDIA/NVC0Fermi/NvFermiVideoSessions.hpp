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

// The decoding sessions of NvFermiVideoCodec (status file L2), each on its own NvFermiVdEngine:
//
//   - NvFermiMpeg12Decoder: MPEG-1 and MPEG-2 4:2:0 through Mpeg2Decoder's offload interface. The CPU decoder reads the headers, keeps
//     its pool of pictures and the display order; the engine decodes each picture into one of three reference slots (two anchors and
//     the picture being decoded, the null slot after them) and the session copies the converted picture into the CPU decoder's planes
//     (a field picture: only the lines of its field). A sequence beyond the engine's limits (Video.md 5) or not 4:2:0 is decoded by the
//     CPU decoder; a picture the engine fails is left grey by it.
//   - NvFermiH264Decoder: H.264 (constrained baseline, main, extended and high, 4:2:0 8-bit; frames, MBAFF frames and field pictures)
//     with H264StreamParser and the decoded picture buffer of h264::Dpb on the host. A hardware reference slot holds a frame while the
//     buffer marks a field of it as a reference; the second field of a complementary pair decodes into its first field's slot with the
//     "second field" bit (Kepler 6.2) and may name that slot as a reference. Every picture is read back at once into the session's
//     frame of its buffer slot (cropped; a field picture only the lines of its field, the other field grey until it comes), from which
//     receive() converts in display order. A stream the engine does not take (4:2:2 and above, high bit depths, lossless, a size beyond
//     the limits) is refused: its packets are Invalid, so the caller falls back to the software codec.
//   - NvFermiVc1Decoder: VC-1 Main and Advanced profile, progressive sequences, through Vc1Decoder's offload interface. The CPU decoder
//     reads the sequence, entry point and picture headers, keeps its pool and the display order; the engine is given the sequence and
//     entry-point fields (Kepler 5.2, 6.2), the picture's frame and slice units as they are in the stream (Advanced profile: the frame
//     start code 00 00 01 0D put in front of a frame that has none, as Mesa's VDPAU state tracker does) and PQUANT for PPP (Kepler 8).
//     BSP parses the picture header and its bit planes itself into the bit-plane buffer (Kepler 4: BSP is that buffer's user). The
//     slots are those of the MPEG session (two anchors and the picture being decoded); a skipped P picture is copied by the CPU decoder
//     and shares the slot of the anchor it repeats. Simple profile (Kepler 6.1), interlaced sequences (Kepler 6.2 has no field or frame
//     coding fields), POSTPROCFLAG streams (Kepler 8: the post-processing deblock is not supported), sizes that are not whole
//     macroblocks (Mesa's VC-1 PPP takes only those) and sizes beyond
//     Video.md 5 are decoded by the CPU decoder; so are the range-reduced and range-mapped streams that Vc1Decoder never offloads.
// x86-64 only: the media codecs (src/Hardware/VideoCodec) are linked into the x86-64 kernel alone, so on the other images these files
// are empty and the instance offers no video_codec() (status file: integration requests).
#pragma once

#if defined(__x86_64__)
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/Software/Vc1.hpp"
#include "Hardware/VideoCodec/Software/Vc1Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"

namespace hardware::nv_fermi {

// Hardware slots of an MPEG session: 0..2, the null slot 3.
inline constexpr uint32_t kNvfVdMpegSlots = 3;

// What a session keeps of the codec device when it is made (it may outlive the device: the instance's stop and suspend detach it): the
// generation, and the codec's checked vuc image and its fw_sizes word on VP4.
struct NvFermiVdMicrocode {
  explicit NvFermiVdMicrocode(allocators::IAllocator& allocator) : image(allocator) {}
  [[nodiscard]] bool take(const NvFermiVideoCodec& codec, NvFermiVpCodec which);
  NvFermiVideo generation = NvFermiVideo::Vp4;
  bool ready = false;
  ByteBuffer image;
  uint32_t sizes = 0;
};

class NvFermiMpeg12Decoder final : public IVideoDecoder, private mpeg2::IOffload {
 public:
  NvFermiMpeg12Decoder(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config);
  NvFermiMpeg12Decoder(const NvFermiMpeg12Decoder&) = delete;
  NvFermiMpeg12Decoder& operator=(const NvFermiMpeg12Decoder&) = delete;

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For the tests.
  const NvFermiVdEngine& engine() const { return engine_; }
  uint64_t pictures_decoded() const { return decoded_; }
  uint64_t pictures_failed() const { return failed_; }

 private:
  // mpeg2::IOffload
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;

  [[nodiscard]] bool open_for(const mpeg2::SequenceHeader& seq);
  [[nodiscard]] bool slot_for(const mpeg2::OffloadPicture& picture, uint8_t* slot);
  [[nodiscard]] bool read_back(const mpeg2::OffloadPicture& picture);

  NvFermiVdMicrocode ucode_;
  DecoderConfig config_;
  NvFermiVdEngine engine_;
  Mpeg2Decoder cpu_;
  NvFermiVpCodec stream_codec_ = NvFermiVpCodec::Mpeg2;
  uint32_t width_ = 0, height_ = 0;
  int8_t hw_of_[mpeg2::kPoolSize];   // the hardware slot holding a pool entry of the CPU decoder (-1: none)
  ByteBuffer row_;
  VideoFrameBuffer out_;
  uint64_t decoded_ = 0, failed_ = 0;
  VideoCodecStatistics stats_;
};

class NvFermiH264Decoder final : public IVideoDecoder {
 public:
  NvFermiH264Decoder(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config);
  NvFermiH264Decoder(const NvFermiH264Decoder&) = delete;
  NvFermiH264Decoder& operator=(const NvFermiH264Decoder&) = delete;

  // Reads the avcC record when there is one. False for a record that does not parse.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::H264; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { dpb_.bump_output(true); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For the tests.
  const NvFermiVdEngine& engine() const { return engine_; }
  uint64_t pictures_decoded() const { return decoded_; }
  int hardware_slot(int dpb_slot) const { return dpb_slot >= 0 && dpb_slot < h264::kMaxPictures ? hw_of_[dpb_slot] : -1; }

 private:
  [[nodiscard]] bool configure_stream(const h264::Sps& sps);
  [[nodiscard]] bool ensure_frame(int slot);
  void paint_grey(int slot, int parity);   // parity -1: the whole frame, else the lines of that field
  [[nodiscard]] bool decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts);
  [[nodiscard]] bool assign_slot(const h264::PictureInfo& current, bool second_field, uint8_t* slot, bool* into_first);
  void fill_picture(const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& header, const h264::PictureInfo& current,
                    uint8_t slot, bool second_field, NvFermiVpH264Picture* out, NvFermiVdPicture* job) const;
  [[nodiscard]] bool read_back(int slot, int parity);   // parity -1: the frame, else the lines of that field

  allocators::IAllocator& allocator_;
  NvFermiVdMicrocode ucode_;
  DecoderConfig config_;
  NvFermiVdEngine engine_;
  H264StreamParser parser_;
  List<H264Slice> slices_;
  List<ConstByteView> nals_;
  h264::Dpb dpb_;
  h264::PictureInfo infos_[h264::kMaxPictures];
  UniquePointer<VideoFrameBuffer> frames_[h264::kMaxPictures];
  int8_t hw_of_[h264::kMaxPictures];   // the hardware slot of a buffer slot's picture (-1: none)
  const h264::Sps* sps_ = nullptr;
  bool configured_ = false, waiting_for_idr_ = true;
  int mb_w_ = 0, mb_h_ = 0;
  uint32_t crop_x_ = 0, crop_y_ = 0, shown_w_ = 0, shown_h_ = 0;
  VideoFrameBuffer out_;
  uint64_t decoded_ = 0;
  VideoCodecStatistics stats_;
};

// Hardware slots of a VC-1 session: 0..2, the null slot 3 (the forward and backward anchors and the picture being decoded).
inline constexpr uint32_t kNvfVdVc1Slots = 3;

// The picture parameters of the engines (Kepler 5.2, 6.2, 8) for a VC-1 sequence and picture as Vc1Decoder read them. BadArgument for a
// profile the engines do not take (Simple, Complex) or a PQUANT outside 1..31.
[[nodiscard]] NvFermiStatus nvf_vd_vc1_picture(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, NvFermiVpVc1Picture* out);

class NvFermiVc1Decoder final : public IVideoDecoder, private vc1::IOffload {
 public:
  NvFermiVc1Decoder(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config);
  NvFermiVc1Decoder(const NvFermiVc1Decoder&) = delete;
  NvFermiVc1Decoder& operator=(const NvFermiVc1Decoder&) = delete;

  // Gives the CPU decoder the codec configuration (Simple and Main profile: STRUCT_C and the container's size; Advanced profile: the
  // sequence header and entry point units, or nothing). False when the vuc microcode is not there (VP4) or the configuration is refused.
  [[nodiscard]] bool prepare();

  VideoCodec codec() const override { return VideoCodec::Vc1; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override;
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  // For the tests.
  const NvFermiVdEngine& engine() const { return engine_; }
  uint64_t pictures_decoded() const { return decoded_; }
  uint64_t pictures_failed() const { return failed_; }
  uint64_t pictures_repeated() const { return repeated_; }   // skipped P pictures (no engine run)

 private:
  // vc1::IOffload
  bool accepts(const vc1::SequenceHeader& seq) override;
  bool decode_picture(const vc1::OffloadPicture& picture) override;

  [[nodiscard]] bool open_for(const vc1::SequenceHeader& seq);
  void release_unkept(const vc1::OffloadPicture& picture, bool* taken);
  [[nodiscard]] bool gather(const vc1::OffloadPicture& picture);
  [[nodiscard]] bool read_back(const vc1::OffloadPicture& picture);

  NvFermiVdMicrocode ucode_;
  DecoderConfig config_;
  NvFermiVdEngine engine_;
  Vc1Decoder cpu_;
  uint32_t width_ = 0, height_ = 0;
  int8_t hw_of_[vc1::kPoolSize];   // the hardware slot holding a pool entry of the CPU decoder (-1: none)
  List<ConstByteView> units_;
  ByteBuffer row_;
  VideoFrameBuffer out_;
  uint64_t decoded_ = 0, failed_ = 0, repeated_ = 0;
  VideoCodecStatistics stats_;
};

// The session create_decoder() hands out (it keeps no reference to `codec`) for `config.codec` (MPEG-2, H.264 or VC-1); null when it
// cannot be made.
UniquePointer<IVideoDecoder> nvf_vd_create_session(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config);

}  // namespace hardware::nv_fermi

#endif  // defined(__x86_64__)
