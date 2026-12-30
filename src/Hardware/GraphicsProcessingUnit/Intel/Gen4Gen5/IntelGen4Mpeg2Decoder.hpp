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

// MPEG-2 decoding on the media pipeline of the 965GM, G4X and Ironlake in VLD mode (docs/Hardware/Intel/Gen4Gen5.Media.md 2 and 3.1,
// checklist I1c), offered through IVideoCodecDevice.
//
// The CPU decoder (Mpeg2Decoder) reads the sequence, picture and slice headers, keeps the reference and display order and the output
// queue; through its offload interface it hands this session each picture's headers and slices. For every picture one batch is built
// on the render ring:
//
//   MI_FLUSH, [before Ironlake: the 3D unit pointers with an empty SF_STATE and a URB_FENCE of empty 3D sections], [965GM: the
//   CACHE_MODE_1 toggle of quirk 48], PIPELINE_SELECT media, URB_FENCE (VFE and CS sections), STATE_BASE_ADDRESS (general base 0,
//   surface base the state block, indirect object base the bitstream), MEDIA_STATE_POINTERS (VFE_STATE and VLD_STATE),
//   CS_URB_STATE, [965GM: the indirect loader's vertex state], CONSTANT_BUFFER, one MEDIA_OBJECT per slice, MI_FLUSH, PIPELINE_SELECT
//   3D, MI_BATCH_BUFFER_END
//
// with the state the batch points at: VFE_STATE (VLD mode, the URB split of 2.3), VLD_STATE (the picture coding extension's fields and
// the kernel remap table: selector s to interface descriptor s), the interface descriptors of the picture structure's kernels
// (IntelGen4Mpeg2Kernels: 16 for frame pictures, 8 for field pictures; constant read length kMpeg2ConstantRegisters), the CURBE (the
// raster-order quantiser matrices and the quantiser scale table), nine R8_SINT surface states (destination, forward and backward
// reference planes) and their binding table. The session waits for the batch, reads the decoded planes back (for a field picture only
// its field's lines) into the CPU decoder's picture, which comes out of receive() like any other.
//
// Each of the CPU decoder's picture slots has a frame in GPU memory (three planes): what a picture is decoded into, and what later
// pictures predict from. A missing reference (a B picture of an open GOP after a seek) binds the destination's planes, so the kernel
// reads defined memory.
//
// Streams the engine does not take are decoded on the CPU, whole sequences at a time: MPEG-1 (the VFE parses ISO/IEC 13818-2 syntax),
// chroma formats other than 4:2:0, more than 128 macroblocks in a row or column (the 7-bit positions of MEDIA_OBJECT and the payload),
// and on the 965GM interlaced sequences (field DCT macroblocks of frame pictures need remap selectors 8..15, whose VLD_STATE dword is
// reserved there: Media 3.1 erratum). A picture that cannot be run (memory, a refused batch, a hang) is left grey and counted as an
// error; nothing falls back to the CPU in the middle of a sequence.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Media.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mpeg2Kernels.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2Core.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_gen4 {

inline constexpr uint32_t kMpeg2MaxMbs = 128;                 // per side: the 7-bit positions (Media 3.1)
inline constexpr uint64_t kMpeg2WaitUs = 2'000'000;           // what a picture's batch is waited for before the hang check
inline constexpr uint32_t kMpeg2SetupDwords = 160;            // the batch around the slices (emit_media_pipeline's longest plus the end)
inline constexpr uint32_t kMpeg2BitstreamPadding = 64;        // zero bytes after the last slice (the VFE's end-of-slice search)
inline constexpr uint32_t kMpeg2InterfaceDescriptors = kMpeg2FrameSelectors;
inline constexpr uint32_t kMpeg2LoaderBytes = 0x200;          // the 965GM indirect loader's vertex buffer (Media 2.2 step 4)

// Why the last picture did not run on the engine (diagnostics and tests).
enum class Mpeg2Failure : uint8_t {
  None = 0,
  NoEngine,        // the device was shut down, or the core does not run
  BadPicture,      // a header or a slice the batch cannot express (a position, a length, a quantiser code, too many slices)
  OutOfMemory,     // GPU memory or GGTT space for the surfaces, the bitstream or the batch
  StateRefused,    // a state or command builder refused (a bug: the session checked its inputs)
  SubmitRefused,   // the core did not take the batch
  BatchFailed,     // the batch did not complete (a hang the core recovered from, a lost device, the wait ran out)
};
const char* mpeg2_failure_name(Mpeg2Failure failure);

// The device's hold on the core, shared with its sessions: shutdown() clears it under the mutex, so a session that outlives the device
// finds no engine instead of a core that is gone. A session holds the mutex for the whole of one picture (a batch and its wait); the
// mutex sleeps, so a decode on another thread is not spun on.
struct IntelGen4VideoLink {
  kernel::Mutex mutex;
  IntelGen4Core* core = nullptr;
};

struct Mpeg2GpuMemory {
  driver::DmaBuffer dma;
  uint32_t gpu = 0;   // 0: not mapped
};

class IntelGen4Mpeg2Decoder final : public IVideoDecoder, private mpeg2::IOffload {
 public:
  IntelGen4Mpeg2Decoder(allocators::IAllocator& allocator, SharedPointer<IntelGen4VideoLink> link, const DecoderConfig& config);
  ~IntelGen4Mpeg2Decoder();
  IntelGen4Mpeg2Decoder(const IntelGen4Mpeg2Decoder&) = delete;
  IntelGen4Mpeg2Decoder& operator=(const IntelGen4Mpeg2Decoder&) = delete;

  // Builds the kernels and the fixed GPU memory (kernels, state block, batch). NotReady when the core does not run, Unsupported on the
  // 965G (no VLD mode, quirk 49) or for a codec configuration (MPEG-2 has none: the sequence header is in the stream), OutOfMemory or
  // NoSpace (GGTT) otherwise.
  [[nodiscard]] MemStatus prepare();

  VideoCodec codec() const override { return VideoCodec::Mpeg2; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override { cpu_.flush(); }
  void reset() override { cpu_.reset(); }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  uint64_t pictures_decoded() const { return decoded_; }   // on the engine
  uint64_t pictures_failed() const { return failed_; }
  uint64_t sequences_refused() const { return refused_; }  // sequence headers the engine did not take (decoded on the CPU)
  Mpeg2Failure last_failure() const { return last_failure_; }
  // The GGTT address of a slot's luma plane (0: none yet), and the batch of the last picture, for tests.
  uint32_t surface_address(uint32_t slot) const;
  uint32_t batch_address() const { return batch_.gpu; }

 private:
  struct Frame {
    Mpeg2GpuMemory memory;
    uint32_t plane[3] = {0, 0, 0};   // GGTT addresses
  };
  struct Picture;

  // mpeg2::IOffload
  bool accepts(const mpeg2::SequenceHeader& seq) override;
  bool decode_picture(const mpeg2::OffloadPicture& picture) override;

  [[nodiscard]] MemStatus allocate(uint64_t bytes, Mpeg2GpuMemory& out);
  void release(Mpeg2GpuMemory& memory);
  void release_all();
  [[nodiscard]] Mpeg2Failure open_frames(IntelGen4Core& core, uint32_t mb_width, uint32_t mb_height);
  [[nodiscard]] Mpeg2Failure upload_bitstream(const mpeg2::OffloadPicture& picture);
  [[nodiscard]] Mpeg2Failure write_state(const mpeg2::OffloadPicture& picture, const Picture& p);
  [[nodiscard]] Mpeg2Failure build_batch(const mpeg2::OffloadPicture& picture, const Picture& p, uint32_t* dwords);
  [[nodiscard]] Mpeg2Failure run_batch(IntelGen4Core& core, uint32_t dwords);
  void read_back(const mpeg2::OffloadPicture& picture, const Frame& frame);
  [[nodiscard]] bool fail(Mpeg2Failure failure);

  allocators::IAllocator& allocator_;
  SharedPointer<IntelGen4VideoLink> link_;
  DecoderConfig config_;
  Mpeg2Decoder cpu_;
  IntelGen4Core* core_ = nullptr;   // while the session is in decode_picture (the link's mutex held)
  Group group_ = Group::I965G;
  GenIndex gen_ = GenIndex::Gen4;
  MediaUrbLayout urb_;
  bool prepared_ = false;
  // The kernels: frame selectors 0..15, then field selectors 0..7, each 64-byte aligned in `kernels_`.
  uint32_t kernel_offset_[kMpeg2FrameSelectors + kMpeg2FieldSelectors] = {};
  Mpeg2GpuMemory kernels_, state_, batch_, bitstream_;
  List<uint32_t> words_;                // the batch as it is built
  ByteBuffer bits_;                     // the slices, one after the other
  Frame frames_[mpeg2::kPoolSize];
  uint32_t mb_width_ = 0, mb_height_ = 0;
  uint32_t pitch_[3] = {0, 0, 0}, rows_[3] = {0, 0, 0};
  VideoFrameBuffer out_;
  VideoCodecStatistics stats_;
  uint64_t decoded_ = 0, failed_ = 0, refused_ = 0;
  Mpeg2Failure last_failure_ = Mpeg2Failure::None;
};

// The video side of the device (IVideoCodecDevice): MPEG-2 sessions on the 965GM, G4X and Ironlake; nothing on the 965G, which has no
// VLD mode and whose IS-mode kernels are not written (R9). H.264 on the G4X/Ironlake BSD needs the AVC kernels of R9 as well.
class IntelGen4VideoCodecDevice final : public IVideoCodecDevice {
 public:
  IntelGen4VideoCodecDevice(allocators::IAllocator& allocator, IntelGen4Core& core);
  ~IntelGen4VideoCodecDevice() { shutdown(); }
  IntelGen4VideoCodecDevice(const IntelGen4VideoCodecDevice&) = delete;
  IntelGen4VideoCodecDevice& operator=(const IntelGen4VideoCodecDevice&) = delete;

  const char* name() const override { return "intel-gen4-video"; }
  // True when the core runs and the chip has VLD mode; info() says what is offered either way.
  bool initialize() override;
  // Sessions still open afterwards find no engine: their pictures come out grey and are counted as errors.
  void shutdown() override;
  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_; }

 private:
  allocators::IAllocator& allocator_;
  IntelGen4Core& core_;
  SharedPointer<IntelGen4VideoLink> link_;
  VideoCodecInfo info_;
  const char* summary_ = "";
};

}  // namespace hardware::intel_gen4
